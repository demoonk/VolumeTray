// VolumeTray — регулировка громкости текущего устройства вывода прокруткой
// мыши над панелью задач. Трей-меню: полноэкранный режим, средняя кнопка
// (mute), запуск при старте Windows, выход.
//
// Громкость меняется через SendInput(VK_VOLUME_*), поэтому Windows сама
// показывает свой системный индикатор и громкость применяется к текущему
// устройству вывода по умолчанию (Bluetooth / USB Audio / HDMI монитора).

#define WIN32_LEAN_AND_MEAN

// INITGUID: mingw-шапка uiautomation.h объявляет GUID'ы (CLSID_CUIAutomation,
// IID_IUIAutomation) как extern; определения берём из того же заголовка при
// включённом INITGUID — нужны для CoCreateInstance.
#define INITGUID

// Целевая ОС — Windows 10/11 (см. manifest.txt). В некоторых сборках MinGW
// (напр. winlibs UCRT) значения по умолчанию ниже, из-за чего
// SetProcessDpiAwarenessContext и GetCurrentProcessToken не объявляются.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <windows.h>
#include <winnt.h>
#include <shellapi.h>
#include <wininet.h>    // фоновая проверка обновлений через GitHub releases API
#include <uiautomation.h> // UI Automation: отличение кнопок таскбара от пустого места
#include <oleauto.h>     // BSTR/SysFreeString (имена элементов UIA)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>     // strstr/strchr/memcpy в разборе JSON релиза

// Fallback для MinGW: эти константы есть в winuser.h/winnt.h MSVC, но не всегда в MinGW
#ifndef KEY_SET
#define KEY_SET          0x0002
#endif
#ifndef SE_GROUP_NAME_AND_COUNT_ASSISTING_SID
#define SE_GROUP_NAME_AND_COUNT_ASSISTING_SID 11
#endif
// WS_EX_FULLSCREEN (0x8000) НЕ описан в Microsoft Learn
// (https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles),
// поэтому он не используется. Полноэкранный режим определяется через
// GetForegroundWindow + GetWindowRect vs MonitorFromWindow/GetMonitorInfoW.
#ifndef NOTIFYICON_VERSION_4
#define NOTIFYICON_VERSION_4 4
#endif

#define APP_NAME       L"VolumeTray"
// Текущая версия. Должна совпадать с тегом последнего релиза GitHub
// (v<версия>) — проверка обновлений сравнивает её с tag_name releases/latest.
#define APP_VERSION_A  "1.1.4"
#define APP_VERSION_W  L"1.1.4"
#define APP_NAME_A     "VolumeTray"
#define TRAY_UID       1u
#define WM_TRAYICON    (WM_APP + 1)
#define WM_TRAYWORK    (WM_APP + 2)   // событие мыши из hook -> обработка в WndProc
#define WM_UPDATEINFO  (WM_APP + 3)   // результат проверки обновления из фонового потока
#define WM_THEMECHANGE (WM_APP + 4)   // смена системной темы (тёмная/светлая)
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E         // горизонтальное колесо (MS_HWHEEL)
#endif
#ifndef WM_MBUTTONDOWN
#define WM_MBUTTONDOWN 0x0207
#endif
#ifndef WM_MBUTTONUP
#define WM_MBUTTONUP   0x0208
#endif
#ifndef WM_MBUTTONDBLCLK
#define WM_MBUTTONDBLCLK 0x0205
#endif
#define IDI_APPICON    101
#define IDT_HOOKRETRY  2u               // id таймера переустановки хука
#define HOOK_RETRY_MS  5000

#define IDM_FULL       1001   // работать в полноэкранном режиме
#define IDM_MUTE       1002   // средняя кнопка на таскбаре = mute
#define IDM_LOGIN      1003   // запуск при старте Windows
#define IDM_EXIT       1004

// Скорость: id 1100..1112 = шаги от -6 до +6 (1106 = 0).
// Значение шага равно номеру строки меню, поэтому submenu читается просто.
#define IDM_SPEED_BASE 1100

// Реверс колеса: простая галочка, меняет только направление громкости.
#define IDM_REVERSE    1113

// Гасить событие колеса/middle, когда его обработала громкость: приложение
// (например YouTube в полноэкранном) его не получает — иначе прокрутка над
// таскбаром ещё и скролит страницу / выкидывает ряд плиток.
#define IDM_SWALLOW    1114

// Пункт «Доступно обновление»: появляется в меню, когда на GitHub вышел
// релиз новее APP_VERSION (см. DoUpdateCheck).
#define IDM_UPDATE     1115

static HINSTANCE  g_hInst;
static HWND       g_hWnd;
static HHOOK      g_hHook;
static NOTIFYICONDATAW g_nid = { sizeof(g_nid) };
static WCHAR      g_iniPath[MAX_PATH];
static WCHAR      g_exePath[MAX_PATH];
static HANDLE     g_hMutex = NULL;   // single-instance; закрывается до перезапуска
static UINT       g_uTaskbarCreated;
static HICON      g_hIcon = NULL;       // для DestroyIcon при выходе
static int        g_trayAdded = 0;      // первый NIM_ADD уже выполнен

static int g_fullscreen = 1;  // 1 = крутить громкость и под полноэкранным приложением
static int g_middleMute = 1;  // 1 = средняя кнопка на пустом месте таскбара = mute
static int g_debug = 0;       // 1 = писать каждое событие хука в %APPDATA%\VolumeTray.log
static int g_speed = 0;        // Скорость: число нажатий на одно движение колеса, от -6 до +6.
                               // 0 = один шаг (физически "0" не может означать "ничего").
                               // Знак инвертирует направление (как колесо мыши).
static int g_reverse = 0;      // Реверс колеса: галочка, меняет направление громкости
static int g_swallow = 1;      // Гасить колесо/middle, если его обработала громкость

// Меню открыто: вспомогательный поток поднимает окна меню (#32768) поверх
// topmost-окон Win11 (flyout «^» / таскбар). См. MenuLiftThreadProc.
static volatile LONG g_menuLiftActive = 0;

// Локализация: язык меню и сообщений по языку Windows (см. DetectLanguage).
enum { LANG_RU = 0, LANG_EN = 1 };
static int g_lang = LANG_EN;

static void LogLine(const char* line);
static int AddTrayIcon(void);
static void LoadIconAndTray(void);
static void DetectLanguage(void);
static void ApplyAppThemeMode(void);
static DWORD WINAPI MenuLiftThreadProc(LPVOID param);

static const WCHAR* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

// --------------------------------------------------------------- настройки ---

static void LoadSettings()
{
    g_fullscreen = GetPrivateProfileIntW(L"Settings", L"Fullscreen", 1, g_iniPath);
    g_middleMute = GetPrivateProfileIntW(L"Settings", L"MiddleMute", 1, g_iniPath);
    g_debug = GetPrivateProfileIntW(L"Settings", L"Debug", 0, g_iniPath);
    g_speed = GetPrivateProfileIntW(L"Settings", L"Speed", 0, g_iniPath);
    if (g_speed < -6) g_speed = -6;
    if (g_speed > 6) g_speed = 6;
    g_reverse = GetPrivateProfileIntW(L"Settings", L"Reverse", 0, g_iniPath);
    g_swallow = GetPrivateProfileIntW(L"Settings", L"Swallow", 1, g_iniPath);
}

static void SaveSetting(const WCHAR* name, int val)
{
    WCHAR buf[8];
    wsprintfW(buf, L"%d", val);
    WritePrivateProfileStringW(L"Settings", name, buf, g_iniPath);
}

// ------------------------------------------------------------ локализация ---

// Все строки интерфейса на двух языках. Язык выбирается по языку Windows
// (GetUserDefaultUILanguage): русский UI -> русский, иначе английский.

typedef struct {
    const WCHAR* menuFullscreen;
    const WCHAR* menuMiddleMute;
    const WCHAR* menuSpeed;
    const WCHAR* menuReverse;
    const WCHAR* menuSwallow;
    const WCHAR* menuAutostart;
    const WCHAR* menuExit;
    const WCHAR* menuUpdate;        // %s — тег нового релиза
    const WCHAR* msgAlreadyRunning;
    const WCHAR* msgTrayIconFail;
    const WCHAR* msgUpdateFail;     // %s — detail сбоя самообновления
} UiStrings;

static const WCHAR kRuFullscreen[] = L"Работать в полноэкранном режиме";
static const WCHAR kRuMiddleMute[] = L"Средняя кнопка на таскбаре — Mute";
static const WCHAR kRuSpeed[]      = L"Скорость";
static const WCHAR kRuReverse[]    = L"Реверс колеса";
static const WCHAR kRuSwallow[]    = L"Гасить колесо (не передавать системе)";
static const WCHAR kRuAutostart[]  = L"Запускать при старте Windows";
static const WCHAR kRuExit[]       = L"Выход";
static const WCHAR kRuUpdate[]     = L"Доступно обновление: %s";
static const WCHAR kRuUpdateFail[] =
    L"Не удалось установить обновление: %s\n\n"
    L"Рабочая версия не тронута.";
static const WCHAR kRuAlready[]    = L"VolumeTray уже запущен (иконка в трее).";
static const WCHAR kRuTrayFail[] =
    L"Иконку в трее добавить не удалось: процесс работает с низким "
    L"уровнем целостности (UIPI запрещает обращение к Explorer).\n\n"
    L"Запустите VolumeTray от имени администратора (или включите "
    L"«Запускать при старте Windows» — там используется обёртка с "
    L"запросом повышения).";

static const WCHAR kEnFullscreen[] = L"Work in fullscreen mode";
static const WCHAR kEnMiddleMute[] = L"Middle-click on taskbar — Mute";
static const WCHAR kEnSpeed[]      = L"Speed";
static const WCHAR kEnReverse[]    = L"Reverse wheel";
static const WCHAR kEnSwallow[]    = L"Swallow wheel (don't pass to system)";
static const WCHAR kEnAutostart[]  = L"Start with Windows";
static const WCHAR kEnExit[]       = L"Exit";
static const WCHAR kEnUpdate[]     = L"Update available: %s";
static const WCHAR kEnUpdateFail[] =
    L"Update failed: %s\n\n"
    L"The running version is untouched.";
static const WCHAR kEnAlready[]    = L"VolumeTray is already running (see the tray icon).";
static const WCHAR kEnTrayFail[] =
    L"Could not add the tray icon: the process runs at a low integrity "
    L"level (UIPI blocks access to Explorer).\n\n"
    L"Run VolumeTray as administrator (or enable \"Start with Windows\" — "
    L"it uses a wrapper that requests elevation).";

static const UiStrings kRu = {
    kRuFullscreen, kRuMiddleMute, kRuSpeed, kRuReverse, kRuSwallow,
    kRuAutostart, kRuExit, kRuUpdate, kRuAlready, kRuTrayFail,
    kRuUpdateFail,
};
static const UiStrings kEn = {
    kEnFullscreen, kEnMiddleMute, kEnSpeed, kEnReverse, kEnSwallow,
    kEnAutostart, kEnExit, kEnUpdate, kEnAlready, kEnTrayFail,
    kEnUpdateFail,
};

static void DetectLanguage(void)
{
    // Язык интерфейса = язык Windows для текущего пользователя; fallback —
    // системный язык, затем английский.
    LANGID lang = GetUserDefaultUILanguage();
    if (!lang) lang = GetSystemDefaultUILanguage();
    g_lang = (PRIMARYLANGID(lang) == LANG_RUSSIAN) ? LANG_RU : LANG_EN;
}

static const UiStrings* S(void)
{
    return (g_lang == LANG_RU) ? &kRu : &kEn;
}

// ------------------------------------------------------------- elevation -----

static DWORD LastSubAuthority(PSID sid)
{
    if (!sid) return 0;
    PUCHAR cnt = GetSidSubAuthorityCount(sid);
    if (!cnt || *cnt == 0) return 0;
    PDWORD a = GetSidSubAuthority(sid, (DWORD)(*cnt) - 1);
    return a ? *a : 0;
}

// Реальный уровень целостности токена. UIPI: процесс с Low IL не может
// обращаться к объектам Medium/High IL — Explorer это Medium, поэтому
// Shell_NotifyIcon(NIM_ADD) возвращает FALSE / err=5 (ACCESS_DENIED).
static DWORD TokenIntegrity(void)
{
    // Буфер = TOKEN_MANDATORY_LABEL + место под SID; иначе err=122.
    static BYTE mem[512];
    DWORD len = 0;
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenIntegrityLevel,
                             mem, sizeof(mem), &len))
        return 0xFFFFFFFFu;
    PTOKEN_MANDATORY_LABEL tml = (PTOKEN_MANDATORY_LABEL)mem;
    DWORD lab = LastSubAuthority(tml->Label.Sid);
    return lab ? lab : 0xFFFFFFFFu;
}

// Администратор ли процесс. IsUserAnAdmin — устаревшая обёртка над
// CheckTokenMembership (Learn рекомендует читать токен), и она возвращает TRUE
// для "filtered token" обычного админа без UAC-поднятия. Здесь нужны оба факта:
//   - membership в Alias\Builtin Administrators (S-1-5-32-544)
//   - полноценный токен (TokenElevationTypeFull), а не отфильтрованный
static int IsProcessElevated(void)
{
    HANDLE tok = GetCurrentProcessToken();
    static BYTE mem[1024];
    DWORD len = 0;

    int isAdmin = 0;
    if (GetTokenInformation(tok, TokenUser, mem, sizeof(mem), &len)) {
        PTOKEN_USER tu = (PTOKEN_USER)mem;
        if (LastSubAuthority(tu->User.Sid) == 544) isAdmin = 1;   // SID S-1-5-32-544
    }

    int fullToken = 0;
    if (GetTokenInformation(tok, TokenElevationType, mem, sizeof(mem), &len)) {
        TOKEN_ELEVATION_TYPE et = *(TOKEN_ELEVATION_TYPE*)mem;
        fullToken = (et == TokenElevationTypeFull);
    }

    // Отдельная проверка membership: токен может быть "restricted", и тогда
    // TokenUser не совпадает с реальными группами.
    if (!isAdmin) {
        static BYTE groups[4096];
        DWORD glen = 0;
        if (GetTokenInformation(tok, TokenGroups, groups, sizeof(groups), &glen)) {
            PTOKEN_GROUPS tg = (PTOKEN_GROUPS)groups;
            for (DWORD i = 0; i < tg->GroupCount; i++) {
                if (LastSubAuthority(tg->Groups[i].Sid) == 544 &&
                    (tg->Groups[i].Attributes & SE_GROUP_USE_FOR_DENY_ONLY) == 0) {
                    isAdmin = 1;
                    break;
                }
            }
        }
    }

    return isAdmin && fullToken;
}

// Запуск при старте Windows. Реестр читается и пишется из HKCU — привилегий не
// требует. Но автозапуск даёт процесс с обычным (не повышенным) токеном, а такой
// процесс не может обратиться к Explorer (Medium IL) -> NIM_ADD err=5. Поэтому в
// Run пишется обёртка через rundll32 c вербом runas: при логоне она запрашивает
// повышение и только затем запускает exe. Rundll32 существует со времён Windows 7,
// путь всегда есть в system32.
static int GetLoginFromRegistry(void)
{
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return 0;
    WCHAR val[1024];
    DWORD sz = sizeof(val), type = 0;
    LONG r = RegQueryValueExW(hk, APP_NAME, NULL, &type, (BYTE*)val, &sz);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return 0;
    // Считаем включённым любой вариант — прямой путь или rundll32-обёртка.
    return val[0] ? 1 : 0;
}

static void SetLoginInRegistry(int enabled)
{
    HKEY hk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET | KEY_READ, &hk) != ERROR_SUCCESS)
        return;
    if (enabled) {
        WCHAR val[1024];
        if (IsProcessElevated()) {
            // Уже повышен — прямой путь, без лишнего UAC-промпта при логоне.
            wsprintfW(val, L"\"%s\"", g_exePath);
        } else {
            // rundll32 с вербом runas: повышение при логоне.
            wsprintfW(val, L"rundll32 shell32,ShellExecByPath -runas \"%s\"", g_exePath);
        }
        RegSetValueExW(hk, APP_NAME, 0, REG_SZ, (const BYTE*)val,
                       (DWORD)((lstrlenW(val) + 1) * sizeof(WCHAR)));
    } else {
        RegDeleteValueW(hk, APP_NAME);
    }
    RegCloseKey(hk);
}

// ----------------------------------------------------------------- утилиты ---

// Точка в полосе таскбара: между рабочей областью (rcWork) и краем монитора
// (rcMonitor) — это и есть полоса панели задач.
static BOOL PointInTaskbarBand(POINT p)
{
    HMONITOR hm = MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
    if (!hm) return FALSE;
    MONITORINFO mi = { sizeof(mi) };
    if (!GetMonitorInfoW(hm, &mi)) return FALSE;
    return PtInRect(&mi.rcMonitor, p) && !PtInRect(&mi.rcWork, p);
}

// Точка над shell-окном таскбара (полоса + класс). На Win11 WindowFromPoint
// над кнопками и над пустым местом возвращает разные shell-классы
// (Shell_TrayWnd, MSTaskSwWClass, XAML-остров), поэтому списком классов
// «кнопку» от «пустого места» не отличишь — это делает UIA
// (IsTaskbarButtonAt ниже). Список классов лишь подтверждает, что точка над
// shell-таскбаром, а не над другим окном, перекрывающим полосу.
static BOOL IsShellTaskbarAt(POINT p)
{
    if (!PointInTaskbarBand(p)) return FALSE;
    HWND w = WindowFromPoint(p);
    if (!w) return FALSE;
    WCHAR cls[64];
    if (!GetClassNameW(w, cls, 64)) return FALSE;
    static const WCHAR* kTrayClasses[] = {
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
        L"XamlExplorerHostIslandWindow", L"TaskbarFrame", L"InputSite.WindowClass",
        L"MSTaskSwWClass", L"TrayNotifyWnd",
    };
    for (size_t i = 0; i < sizeof(kTrayClasses) / sizeof(kTrayClasses[0]); i++)
        if (_wcsicmp(cls, kTrayClasses[i]) == 0) return TRUE;
    return FALSE;
}

static BOOL PointOnTaskbar(POINT p)
{
    return IsShellTaskbarAt(p) || PointInTaskbarBand(p);
}

// --- UI Automation: точка над кнопкой таскбара (кнопка приложения, Пуск,
// Поиск, иконки трея) или над пустым местом (включая зазоры между кнопками).
// На уровне окон кнопки и пустое место не отличишь (см. IsShellTaskbarAt),
// а UIA-дерево отличишь: кнопка — ControlType.Button, у пустого места Button
// нет ни в одной ячейке цепи до корня «Taskbar». Координаты: UIA использует
// ФИЗИЧЕСКИЕ пиксели экрана — в процессе PerMonitorV2 те же, что у
// MSLLHOOKSTRUCT.pt и GetMonitorInfoW. Вызывать только из message loop: COM
// медленный, hook обязан вернуться за миллисекунды.
static IUIAutomation* g_uia = NULL;
static int g_uiaTried = 0;

static void EnsureUia(void)
{
    if (g_uiaTried) return;
    g_uiaTried = 1;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, (void**)&g_uia);
    if (FAILED(hr) || !g_uia) {
        g_uia = NULL;
        if (g_debug) {
            char buf[64];
            snprintf(buf, sizeof(buf), "uia: CoCreateInstance failed hr=0x%lx",
                     (unsigned long)hr);
            LogLine(buf);
        }
    }
}

static int IsTaskbarButtonAt(POINT p)
{
    EnsureUia();
    if (!g_uia) return 0;   // UIA недоступен: считаем пустым местом (старое поведение)
    IUIAutomationElement* el = NULL;
    if (FAILED(g_uia->ElementFromPoint(p, &el)) || !el) return 0;
    IUIAutomationTreeWalker* walker = NULL;
    g_uia->get_ControlViewWalker(&walker);
    int isButton = 0;
    IUIAutomationElement* cur = el;
    for (int i = 0; i < 8 && cur; i++) {
        CONTROLTYPEID ct = 0;
        cur->get_CurrentControlType(&ct);
        long c = (long)ct;
        int stop = (c == UIA_ButtonControlTypeId || c == UIA_SplitButtonControlTypeId ||
                    c == UIA_MenuItemControlTypeId);
        IUIAutomationElement* par = NULL;
        if (walker && !stop) walker->GetParentElement(cur, &par);
        cur->Release();
        if (stop) { isButton = 1; break; }
        cur = par;
    }
    if (walker) walker->Release();
    return isButton;
}

// Экранное «шел-окно», которое не надо считать полноэкранным приложением.
static BOOL IsShellForeground(HWND w)
{
    static const WCHAR* kExcluded[] = {
        L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
        L"NotifyIconOverflowWindow", L"Windows.UI.Core.CoreWindow",
        L"XamlExplorerHostIslandWindow", L"TopLevelWindowForOverflowXamlIsland",
    };
    WCHAR cls[96];
    if (!GetClassNameW(w, cls, 96)) return FALSE;
    for (size_t i = 0; i < sizeof(kExcluded) / sizeof(kExcluded[0]); i++)
        if (_wcsicmp(cls, kExcluded[i]) == 0) return TRUE;
    return FALSE;
}

static BOOL IsFullscreenForeground()
{
    HWND fg = GetForegroundWindow();
    if (!fg || IsShellForeground(fg)) return FALSE;
    // Правило по документации: foreground window + её rect против rcMonitor.
    // WS_EX_FULLSCREEN (0x8000) в Learn не описан — не используем.
    if (IsZoomed(fg)) return FALSE; // с maximized-окном обычно видно панель задач
    HMONITOR hm = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    if (!GetMonitorInfoW(hm, &mi)) return FALSE;
    RECT r;
    if (!GetWindowRect(fg, &r)) return FALSE;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
           r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

// Системная клавиша громкости через SendInput — Windows сама рисует OSD
// и применяет к устройству, выбранному в системе по умолчанию.
// ВАЖНО: вызывается только из WndProc, НИКОГДА из hook-процедуры.
static int SendVolumeKey(WORD vk)
{
    INPUT in[2];
    ZeroMemory(in, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    in[1] = in[0];
    in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    UINT n = SendInput(2, in, sizeof(INPUT));
    if (n == 0) {
        char buf[64];
        snprintf(buf, sizeof(buf), "SendInput failed err=%lu", GetLastError());
        LogLine(buf);
    }
    return (int)n;
}

// Копия события для передачи из hook в message loop.
typedef struct { int event; POINT pt; int delta; int handled; } EventRec;

// Решение «это событие обработает громкость» (для колеса) — нужно и в hook,
// чтобы знать, гасить ли событие. Разрешены только read-only проверки,
// которые не шлют сообщения другим процессам (WindowFromPoint/GetClassName
// не sendMessage): hook обязан вернуться за единицы мс, иначе его снимает
// LowLevelHooksTimeout.
static int VolumeWillHandle(POINT p)
{
    if (!PointOnTaskbar(p)) return 0;
    if (g_fullscreen) return 1;                       // крутим и под полноэкранным
    return IsFullscreenForeground() ? 0 : 1;
}

// Средняя кнопка: пара DOWN/UP ВСЕГДА проходит в shell (не гасится).
// Симметричный пропуск не может оставить shell в состоянии «кнопка нажата» —
// в v1.0.0 ввод зависал, потому что гасился только UP, а DOWN доходил до
// shell. Решение о mute принимается при отпускании в message loop
// (WM_TRAYWORK): над кнопкой (UIA) нажатие уходит самой кнопке, над пустым
// местом отправляем mute. UIA в hook недопустим: COM медленный, а
// LowLevelHooksTimeout тихо снимает hook.

// Hook должен возвращаться за единицы миллисекунд: пока hook не вернулся,
// shell (XAML-таскбар) не может обработать (dispatch) событие — при
// превышении LowLevelHooksTimeout хук тихо снимается, а UI показывает
// «частичную занятость» курсора. Поэтому hook только копирует событие и
// PostMessage-ит его; вся логика — в WndProc (WM_TRAYWORK).
static LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp)
{
    if (code < 0 || !g_hWnd)
        return CallNextHookEx(g_hHook, code, wp, lp);

    MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;

    if (wp == WM_MBUTTONUP) {
        // Отпускание: событие уходит в message loop — там (не в hook) по UIA
        // решается mute. Пара не гасится: shell сам обрабатывает кнопку
        // (DOWN тоже проходит — симметрично).
        EventRec* rec = (EventRec*)malloc(sizeof(EventRec));
        if (rec) {
            rec->event = (int)wp;
            rec->pt = ms->pt;
            rec->delta = 0;
            rec->handled = 1;
            if (!PostMessageW(g_hWnd, WM_TRAYWORK, 0, (LPARAM)rec)) free(rec);
        }
    } else if (wp == WM_MOUSEWHEEL || wp == WM_MOUSEHWHEEL) {
        EventRec* rec = (EventRec*)malloc(sizeof(EventRec));
        if (rec) {
            rec->event = (int)wp;
            rec->pt = ms->pt;
            rec->delta = (int)(short)HIWORD(ms->mouseData); // signed delta
            rec->handled = VolumeWillHandle(ms->pt) ? 1 : 0;
            if (rec->handled && g_swallow) {
                // Событие гасим: ниже hook-а оно не пройдёт, приложение не
                // получит прокрутку (YouTube в полноэкранном перестанет
                // скроллить/показывать плитки, когда колесо над таскбаром).
                // Колесо — событие без пары down/up, гасить его безопасно.
                if (!PostMessageW(g_hWnd, WM_TRAYWORK, 0, (LPARAM)rec)) free(rec);
                return 1;
            }
            if (!PostMessageW(g_hWnd, WM_TRAYWORK, 0, (LPARAM)rec)) free(rec);
        }
    }
    return CallNextHookEx(g_hHook, code, wp, lp);
}

// Уровень целостности процесса (S-1-16-*). Нужен для диагностики NIM_ADD:
// UIPI запрещает lower-IL процессам слать сообщения/shell-вызовы в более
// высокий уровень (Explorer = Medium). Источник:
// https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-changewindowmessagefilterex
static const char* IntegrityLevelName(void)
{
    static char buf[32];
    DWORD lab = TokenIntegrity();
    if (lab == 0xFFFFFFFFu) {
        snprintf(buf, sizeof(buf), "? err=%lu", (unsigned long)GetLastError());
        return buf;
    }
    // Уровни целостности (S-1-16-*): 0 Untrusted, 4096 Low, 8192 Medium,
    // 12288 High, 16384 System.
    const char* n = (lab == 0)     ? "Untrusted" : (lab == 4096)  ? "Low"   :
                    (lab == 8192)  ? "Medium"    : (lab == 12288) ? "High"  :
                    (lab == 16384) ? "System"    : "?";
    snprintf(buf, sizeof(buf), "%s(S-1-16-%lu)", n, (unsigned long)lab);
    return buf;
}

// Строка в лог %APPDATA%\VolumeTray.log (диагностика отказа хука)
static void LogLine(const char* line)
{
    if (!g_debug) return;   // лог пишется только при Debug=1
    WCHAR path[MAX_PATH];
    FILE* f = NULL;
    // Лог рядом с exe (надежно читается), затем fallback в %APPDATA%.
    lstrcpynW(path, g_exePath, MAX_PATH);
    WCHAR* sep = wcsrchr(path, L'\\');
    if (sep) lstrcpyW(sep + 1, L"VolumeTray.log");
    else lstrcatW(path, L"\\VolumeTray.log");
    f = _wfopen(path, L"a");   // "at" запрещён UIPI при High IL
    if (!f && GetEnvironmentVariableW(L"APPDATA", path, MAX_PATH)) {
        lstrcatW(path, L"\\VolumeTray.log");
        f = _wfopen(path, L"a");   // UIPI при High IL
    }
    if (!f) return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

static int g_shellIconSize = 32;   // размер, который реально использует shell

// Запуск самого себя с повышением. Verb "runas" — документированный способ
// запросить повышение через ShellExecuteW; UAC-промпт при этом появляется,
// и это ожидаемо: без повышения процесс остаётся с фильтрованным токеном
// (Low IL для процессов из песочницы / filtered token для админа), а UIPI
// запрещает ему обращаться к Explorer (Medium IL) -> NIM_ADD err=5.
static int SelfElevate(void)
{
    WCHAR dir[MAX_PATH];
    lstrcpynW(dir, g_exePath, MAX_PATH);
    WCHAR* sep = wcsrchr(dir, L'\\');
    if (sep) *sep = 0;

    HINSTANCE r = ShellExecuteW(NULL, L"runas", g_exePath, NULL, dir, SW_HIDE);
    return ((INT_PTR)r > 21) ? 1 : 0;
}

// Установка хука; при отказе — запись в лог и таймер на повторную попытку.
static void InstallHook(void)
{
    if (g_hHook) return;
    g_hHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, g_hInst, 0);
    if (!g_hHook) LogLine("SetWindowsHookEx(WH_MOUSE_LL) failed");
    else LogLine("hook installed");
    // Watchdog-таймер должен жить постоянно: Windows умеет тихо снимать
    // LL-хук по LowLevelHooksTimeout, и об этом нет никакого уведомления.
    if (g_hWnd) SetTimer(g_hWnd, IDT_HOOKRETRY, HOOK_RETRY_MS, NULL);
}

// ------------------------------------------------------------- обновления ---

// Фоновая проверка релизов на GitHub: один раз через минуту после запуска и
// далее раз в час. Запрашивается releases/latest, tag_name сравнивается
// с APP_VERSION; если релиз новее, g_update заполняется (WM_UPDATEINFO) и в
// меню появляется пункт «Доступно обновление» (открывает страницу релиза).

#define UPDATE_INITIAL_CHECK_MS (60u * 1000u)
#define UPDATE_PERIOD_MS        (3600u * 1000u)              // раз в час

typedef struct {
    WCHAR tag[48];    // тег последнего релиза, напр. L"v1.2.0"
    WCHAR url[600];   // html_url страницы релиза
    WCHAR downloadUrl[600];   // прямая ссылка на ассет VolumeTray.exe
} UpdateInfo;

static UpdateInfo* g_update = NULL;   // заполняется в WndProc, читается в ShowMenu

// Разбирает "X.Y.Z" (допустим префикс 'v'). Возвращает 0 при неудаче.
static int ParseVersion(const char* s, int* maj, int* min, int* patch)
{
    if (!s || !maj || !min || !patch) return 0;
    if (*s == 'v' || *s == 'V') s++;
    int a = 0, b = 0, c = 0;
    int parts = sscanf(s, "%d.%d.%d", &a, &b, &c);
    if (parts < 1) return 0;
    *maj = a;
    *min = (parts >= 2) ? b : 0;
    *patch = (parts >= 3) ? c : 0;
    return 1;
}

// >0 если a новее b, 0 если равны, <0 если a старее.
static int CompareVersions(const char* a, const char* b)
{
    int amaj, amin, apatch, bmaj, bmin, bpatch;
    if (!ParseVersion(a, &amaj, &amin, &apatch)) return 0;
    if (!ParseVersion(b, &bmaj, &bmin, &bpatch)) return 0;
    if (amaj != bmaj) return amaj - bmaj;
    if (amin != bmin) return amin - bmin;
    return apatch - bpatch;
}

// Запрос releases/latest через WinINet (read-only GET) и разбор tag_name /
// html_url. В JSON releases/latest оба поля лежат в первых сотнях байт,
// поэтому хватает одного буфера на 8 КБ. Ошибки сети/парсинга тихие:
// при Debug=1 пишутся в лог, пункт меню просто не появляется.
static void DoUpdateCheck(void)
{
    HINTERNET hInet = InternetOpenW(L"VolumeTray/" APP_VERSION_W,
                                    INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (!hInet) {
        if (g_debug) LogLine("update check: InternetOpen failed");
        return;
    }
    DWORD tmo = 15000;   // без явных таймаутов поток мог бы висеть долго
    InternetSetOptionW(hInet, INTERNET_OPTION_CONNECT_TIMEOUT, &tmo, sizeof(tmo));
    InternetSetOptionW(hInet, INTERNET_OPTION_SEND_TIMEOUT, &tmo, sizeof(tmo));
    InternetSetOptionW(hInet, INTERNET_OPTION_RECEIVE_TIMEOUT, &tmo, sizeof(tmo));

    HINTERNET hUrl = InternetOpenUrlW(hInet,
        L"https://api.github.com/repos/demoonk/VolumeTray/releases/latest",
        L"Accept: application/vnd.github+json\r\n", 0,
        INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (!hUrl) {
        char buf[96];
        snprintf(buf, sizeof(buf), "update check: open failed err=%lu", GetLastError());
        if (g_debug) LogLine(buf);
        InternetCloseHandle(hInet);
        return;
    }

    char json[32768];
    DWORD total = 0, read = 0;
    while (total < sizeof(json) - 1 &&
           InternetReadFile(hUrl, json + total,
                            (DWORD)(sizeof(json) - 1 - total), &read) && read > 0)
        total += read;
    json[total] = 0;
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hInet);

    const char* tn = strstr(json, "\"tag_name\":\"");
    const char* hu = strstr(json, "\"html_url\":\"");
    if (!tn || !hu) {
        if (g_debug) LogLine("update check: unexpected response");
        return;
    }

    // Тег релиза: "tag_name":"v1.2.0".
    tn += 12;
    const char* tend = strchr(tn, '"');
    DWORD tagLen = tend ? (DWORD)(tend - tn) : 0;
    if (tagLen == 0 || tagLen >= 48) {
        if (g_debug) LogLine("update check: bad tag_name");
        return;
    }
    char tag[48];
    memcpy(tag, tn, tagLen);
    tag[tagLen] = 0;

    if (CompareVersions(tag, APP_VERSION_A) <= 0) {
        // Релиза новее нет — пункт меню не добавляем; заодно сбрасываем
        // устаревший g_update (релиз мог удалить/переместить с прошлого
        // раза — иначе мёртвый пункт висел бы в меню до перезапуска).
        char buf[96];
        snprintf(buf, sizeof(buf), "update check: latest %s not newer than %s",
                 tag, APP_VERSION_A);
        if (g_debug) LogLine(buf);
        PostMessageW(g_hWnd, WM_UPDATEINFO, 0, 0);
        return;
    }

    // Ссылка на релиз: первое "html_url" в JSON — это URL самого релиза.
    hu += 12;
    const char* hend = strchr(hu, '"');
    DWORD urlLen = hend ? (DWORD)(hend - hu) : 0;
    if (urlLen == 0 || urlLen >= 600) {
        if (g_debug) LogLine("update check: bad html_url");
        return;
    }
    char url[600];
    memcpy(url, hu, urlLen);
    url[urlLen] = 0;

    // Прямая ссылка на ассет: browser_download_url в assets[]; если не
    // нашли (JSON глубже буфера и т.п.) — конструируем из тега.
    char dl[600];
    dl[0] = 0;
    const char* an = strstr(json, "\"name\":\"" APP_NAME_A ".exe\"");
    const char* bu = an ? strstr(an, "\"browser_download_url\":\"") : NULL;
    if (bu) {
        bu += 24;   // strlen("\"browser_download_url\":\"")
        const char* bend = strchr(bu, '"');
        DWORD dlLen = bend ? (DWORD)(bend - bu) : 0;
        if (dlLen > 0 && dlLen < 600) {
            memcpy(dl, bu, dlLen);
            dl[dlLen] = 0;
        }
    }
    if (!dl[0])
        snprintf(dl, sizeof(dl),
                 "https://github.com/demoonk/VolumeTray/releases/download/%s/"
                 APP_NAME_A ".exe", tag);

    UpdateInfo* ui = (UpdateInfo*)malloc(sizeof(UpdateInfo));
    if (!ui) return;
    ZeroMemory(ui, sizeof(*ui));
    MultiByteToWideChar(CP_UTF8, 0, tag, -1, ui->tag,
                        (int)((sizeof(ui->tag) - 1) / sizeof(WCHAR)));
    MultiByteToWideChar(CP_UTF8, 0, url, -1, ui->url,
                        (int)((sizeof(ui->url) - 1) / sizeof(WCHAR)));
    MultiByteToWideChar(CP_UTF8, 0, dl, -1, ui->downloadUrl,
                        (int)((sizeof(ui->downloadUrl) - 1) / sizeof(WCHAR)));
    if (!PostMessageW(g_hWnd, WM_UPDATEINFO, 0, (LPARAM)ui)) free(ui);
    if (g_debug) {
        char buf[128];
        snprintf(buf, sizeof(buf), "update check: new release %s", tag);
        LogLine(buf);
    }
}

// Поток проверки: первый вопрос через минуту после запуска, далее — раз
// в час. Поток живёт до выхода процесса (ExitProcess его снимает).
static DWORD WINAPI UpdateCheckThread(LPVOID)
{
    for (;;) {
        Sleep(UPDATE_INITIAL_CHECK_MS);
        DoUpdateCheck();
        Sleep(UPDATE_PERIOD_MS);
    }
}

// ------------------------------------------------------- самообновление -----

// Клик по «Доступно обновление»: скачать ассет релиза во временный файл,
// заменить текущий exe на месте и запустить новую копию. Перезаписать
// работающий exe нельзя (файл занят), зато его можно переименовать —
// поэтому схема: MoveFile в .old + копия нового на его место. На любом
// сбое — откат .old обратно и сообщение; рабочая версия не тронута.
//
// Мьютекс single-instance закрываем ДО запуска новой копии: иначе новая
// программа увидит ERROR_ALREADY_EXISTS и выйдет, пока старый процесс
// ещё не успел умереть.
static void DoSelfUpdate(void)
{
    if (!g_update || !g_update->downloadUrl[0]) return;

    const UiStrings* s = S();
    WCHAR detail[192];
    WCHAR msg[320];
    WCHAR tmpPath[MAX_PATH];
    WCHAR dir[MAX_PATH];
    WCHAR oldPath[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir)) return;
    wsprintfW(tmpPath, L"%sVolumeTray-update-%lu.exe", dir, GetCurrentProcessId());
    wsprintfW(oldPath, L"%s.old", g_exePath);

    // --- 1. скачать ассет во временный файл ---
    BOOL ok = TRUE;
    DWORD total = 0, read = 0, written = 0;
    char mz0 = 0, mz1 = 0;
    HANDLE hFile = CreateFileW(tmpPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
    HINTERNET hInet = InternetOpenW(L"VolumeTray/" APP_VERSION_W,
                                    INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    HINTERNET hUrl = (hInet && hFile)
        ? InternetOpenUrlW(hInet, g_update->downloadUrl, NULL, 0,
                           INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0)
        : NULL;
    BOOL urlOk = (hUrl != NULL);
    if (!hUrl) ok = FALSE;
    char buf[65536];
    while (ok) {
        if (!InternetReadFile(hUrl, buf, sizeof(buf), &read)) { ok = FALSE; break; }
        if (read == 0) break;   // конец потока
        if (total == 0) { mz0 = buf[0]; mz1 = buf[1]; }
        if (!WriteFile(hFile, buf, read, &written, NULL) || written != read) {
            ok = FALSE;
            break;
        }
        total += read;
    }
    if (hUrl)  InternetCloseHandle(hUrl);
    if (hInet) InternetCloseHandle(hInet);
    if (hFile) CloseHandle(hFile);
    if (ok && (total < 100 * 1024 || mz0 != 'M' || mz1 != 'Z')) ok = FALSE;
    if (!ok) {
        if (!urlOk) wsprintfW(detail, L"download failed (err=%lu)", GetLastError());
        else        wsprintfW(detail, L"downloaded file is not a VolumeTray executable");
        DeleteFileW(tmpPath);
        wsprintfW(msg, s->msgUpdateFail, detail);
        MessageBoxW(NULL, msg, APP_NAME, MB_OK | MB_ICONERROR);
        return;
    }

    // --- 2. заменить exe на месте ---
    DeleteFileW(oldPath);   // остатки прошлой неудачной попытки
    if (!MoveFileW(g_exePath, oldPath)) {
        wsprintfW(detail, L"cannot rename the running executable (err=%lu)",
                  GetLastError());
        DeleteFileW(tmpPath);
        wsprintfW(msg, s->msgUpdateFail, detail);
        MessageBoxW(NULL, msg, APP_NAME, MB_OK | MB_ICONERROR);
        return;
    }
    if (!CopyFileW(tmpPath, g_exePath, FALSE)) {
        MoveFileW(oldPath, g_exePath);   // откат
        wsprintfW(detail, L"cannot write the new executable (err=%lu)",
                  GetLastError());
        DeleteFileW(tmpPath);
        wsprintfW(msg, s->msgUpdateFail, detail);
        MessageBoxW(NULL, msg, APP_NAME, MB_OK | MB_ICONERROR);
        return;
    }
    DeleteFileW(tmpPath);

    // --- 3. перезапуск: иконка, мьютекс, новая копия ---
    if (g_debug) LogLine("update: exe replaced, restarting");
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_hMutex) { CloseHandle(g_hMutex); g_hMutex = NULL; }
    ShellExecuteW(NULL, L"open", g_exePath, NULL, NULL, SW_SHOWNORMAL);
    ExitProcess(0);
}

// ------------------------------------------------------------------ меню ----

static void ShowMenu()
{
    const UiStrings* s = S();
    HMENU m = CreatePopupMenu();

    // Первая строка меню — версия программы (неактивная, informational).
    WCHAR verLabel[64];
    swprintf(verLabel, L"%s %s", APP_NAME, APP_VERSION_W);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, verLabel);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);

    // Пункт обновления появляется только когда на GitHub релиз новее нашей
    // версии (g_update заполняется из фонового потока, WM_UPDATEINFO).
    if (g_update) {
        WCHAR label[96];
        wsprintfW(label, s->menuUpdate, g_update->tag);
        AppendMenuW(m, MF_STRING, IDM_UPDATE, label);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }

    AppendMenuW(m, MF_STRING, IDM_FULL, s->menuFullscreen);
    AppendMenuW(m, MF_STRING, IDM_MUTE, s->menuMiddleMute);

    // Скорость: число нажатий на одно движение колеса. Подменю от -6 до +6.
    HMENU sm = CreatePopupMenu();
    for (int v = -6; v <= 6; v++) {
        WCHAR label[16];
        if (v > 0) wsprintfW(label, L"+%d", v);
        else if (v < 0) wsprintfW(label, L"%d", v);   // минус уже в строке
        else lstrcpyW(label, L"0");
        AppendMenuW(sm, MF_STRING, IDM_SPEED_BASE + v + 6, label);
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sm, s->menuSpeed);

    // Реверс колеса: галочка. Меняет направление громкости, скорость не трогает.
    AppendMenuW(m, MF_STRING, IDM_REVERSE, s->menuReverse);

    // Гасить колесо: галочка. Если событие обработала громкость, оно не уходит
    // дальше по цепочке hook-ов (приложение под курсором его не увидит).
    AppendMenuW(m, MF_STRING, IDM_SWALLOW, s->menuSwallow);

    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_LOGIN, s->menuAutostart);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_EXIT, s->menuExit);

    CheckMenuItem(m, IDM_FULL, g_fullscreen ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_MUTE, g_middleMute ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(sm, IDM_SPEED_BASE + g_speed + 6, MF_CHECKED);
    CheckMenuItem(m, IDM_REVERSE, g_reverse ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_SWALLOW, g_swallow ? MF_CHECKED : MF_UNCHECKED);
    CheckMenuItem(m, IDM_LOGIN, GetLoginFromRegistry() ? MF_CHECKED : MF_UNCHECKED);

    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_hWnd); // чтобы меню закрывалось по клику вне
    // Win11-flyout (панель с «^») и таскбар — topmost-окна и рисуют себя
    // поверх обычного меню, закрывая пункт «Выход». Окно меню (#32768)
    // создаётся внутри TrackPopupMenuEx и не является owned-popup владельца,
    // поэтому topmost владельца на него не влияет. Пока меню открыто,
    // вспомогательный поток поднимает окно меню в topmost-полосу
    // (MenuLiftThreadProc) — меню оказывается поверх flyout/таскбара.
    InterlockedExchange(&g_menuLiftActive, 1);
    HANDLE hLift = CreateThread(NULL, 0, MenuLiftThreadProc, NULL, 0, NULL);
    int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                               p.x, p.y, g_hWnd, NULL);
    InterlockedExchange(&g_menuLiftActive, 0);
    if (hLift) { WaitForSingleObject(hLift, 200); CloseHandle(hLift); }
    PostMessageW(g_hWnd, WM_NULL, 0, 0); // сброс «захвата» после меню
    // После закрытия меню возвращаем фокус области уведомлений:
    // https://learn.microsoft.com/en-us/windows/win32/shell/taskbar
    if (g_trayAdded) Shell_NotifyIconW(NIM_SETFOCUS, &g_nid);
    if (cmd == IDM_FULL)  { g_fullscreen ^= 1;  SaveSetting(L"Fullscreen", g_fullscreen); }
    else if (cmd == IDM_MUTE) { g_middleMute ^= 1; SaveSetting(L"MiddleMute", g_middleMute); }
    else if (cmd >= IDM_SPEED_BASE && cmd <= IDM_SPEED_BASE + 12) {
        g_speed = cmd - IDM_SPEED_BASE - 6;
        SaveSetting(L"Speed", g_speed);
    }
    else if (cmd == IDM_REVERSE) { g_reverse ^= 1; SaveSetting(L"Reverse", g_reverse); }
    else if (cmd == IDM_SWALLOW) { g_swallow ^= 1; SaveSetting(L"Swallow", g_swallow); }
    else if (cmd == IDM_UPDATE) {
        DoSelfUpdate();
    }
    else if (cmd == IDM_LOGIN) {
        SetLoginInRegistry(GetLoginFromRegistry() ? 0 : 1);
    }
    else if (cmd == IDM_EXIT) { PostMessageW(g_hWnd, WM_CLOSE, 0, 0); }
    DestroyMenu(sm);
    DestroyMenu(m);
}

// ------------------------------------------------------- тема (тёмная/светлая) ---

//uxtheme.dll (недокументированные ординалы, сборки 19041+ и новее):
//  135 SetPreferredAppMode(0=default, 1=force light, 2=force dark, 3=allow dark)
//  136 AllowDarkModeForWindow(HWND, BOOL)
//  133 FlushMenuThemes() — перерисовать открытые меню под новую тему
// По умолчанию в Win11 классическое HMENU-меню рисуется светлым даже при
// тёмной теме системы; эти вызовы включают тёмное оформление меню для процесса.
typedef BOOL (WINAPI *tSetPreferredAppMode)(int);
typedef BOOL (WINAPI *tAllowDarkModeForWindow)(HWND, BOOL);
typedef void (WINAPI *tFlushMenuThemes)(void);
static tSetPreferredAppMode    pSetPreferredAppMode    = NULL;
static tAllowDarkModeForWindow pAllowDarkModeForWindow = NULL;
static tFlushMenuThemes        pFlushMenuThemes        = NULL;

static void LoadThemeApis(void)
{
    HMODULE h = LoadLibraryW(L"uxtheme.dll");
    if (!h) return;
    pSetPreferredAppMode    = (tSetPreferredAppMode)   GetProcAddress(h, MAKEINTRESOURCEA(135));
    pAllowDarkModeForWindow = (tAllowDarkModeForWindow)GetProcAddress(h, MAKEINTRESOURCEA(136));
    pFlushMenuThemes        = (tFlushMenuThemes)       GetProcAddress(h, MAKEINTRESOURCEA(133));
}

// 1 = светлая тема для приложений, 0 = тёмная
// (HKCU\...\Themes\Personalize\AppsUseLightTheme).
static int GetAppsLightTheme(void)
{
    HKEY k = NULL;
    DWORD v = 1, cb = sizeof(v), type = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"AppsUseLightTheme", NULL, &type, (BYTE*)&v, &cb) != ERROR_SUCCESS)
            v = 1;
        RegCloseKey(k);
    }
    return (int)v;
}

// Применить текущую тему системы к меню: тёмная система — тёмное меню.
static void ApplyAppThemeMode(void)
{
    if (!pSetPreferredAppMode) return;
    int dark = (GetAppsLightTheme() == 0);
    pSetPreferredAppMode(dark ? 2 : 1);   // 2 = force dark, 1 = force light
    if (pAllowDarkModeForWindow && g_hWnd)
        pAllowDarkModeForWindow(g_hWnd, dark ? TRUE : FALSE);
    if (pFlushMenuThemes) pFlushMenuThemes();
    if (g_debug) {
        char b[64];
        snprintf(b, sizeof(b), "theme: %s menu applied", dark ? "dark" : "light");
        LogLine(b);
    }
}

// Наблюдение за сменой темы (Параметры -> Персонализация -> Цвета):
// синхронное ожидание в отдельном потоке; при изменении — сообщение окну.
static DWORD WINAPI ThemeWatchThread(LPVOID param)
{
    (void)param;
    HKEY k = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &k) != ERROR_SUCCESS)
        return 0;
    for (;;) {
        HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!ev) break;
        if (RegNotifyChangeKeyValue(k, FALSE, REG_NOTIFY_CHANGE_LAST_SET, ev, FALSE) != ERROR_SUCCESS) {
            CloseHandle(ev);
            break;
        }
        WaitForSingleObject(ev, INFINITE);
        CloseHandle(ev);
        PostMessageW(g_hWnd, WM_THEMECHANGE, 0, 0);
    }
    RegCloseKey(k);
    return 0;
}

// ------------------------------------------------------ Z-порядок меню (topmost) ---

// Win11-flyout (панель с «^») и таскбар — topmost-окна и рисуют себя поверх
// обычного меню, закрывая пункт «Выход». Окно меню (#32768) создаётся внутри
// TrackPopupMenuEx и не является owned-popup владельца, поэтому topmost
// владельца на него не влияет. Пока меню открыто, вспомогательный поток
// поднимает окна меню процесса в topmost-полосу — меню оказывается поверх
// flyout/таскбара. Смена Z-порядка с SWP_NOACTIVATE ввод меню не прерывает.
static BOOL CALLBACK LiftMenuProc(HWND hwnd, LPARAM lp)
{
    (void)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    WCHAR cls[32];
    if (GetClassNameW(hwnd, cls, 31) == 0) return TRUE;
    if (lstrcmpW(cls, L"#32768") != 0) return TRUE;
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return TRUE;
}

static DWORD WINAPI MenuLiftThreadProc(LPVOID param)
{
    (void)param;
    while (g_menuLiftActive) {
        EnumWindows(LiftMenuProc, 0);
        Sleep(10);
    }
    return 0;
}

// ------------------------------------------------------------- окно/трей -----

static int AddTrayIcon(void)
{
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hWnd = g_hWnd;
    g_nid.uID = TRAY_UID;
    lstrcpynW(g_nid.szTip, L"VolumeTray", ARRAYSIZE(g_nid.szTip));

    if (!g_trayAdded) {
        // Первая регистрация — NIM_ADD. ПОРЯДОК ВАЖЕН: при NIM_ADD поле
        // version должно быть 0; версию задаём отдельным NIM_SETVERSION после.
        // (version != 0 на ADD -> Shell_NotifyIcon возвращает FALSE.)
        if (!Shell_NotifyIconW(NIM_ADD, &g_nid)) {
            DWORD err = GetLastError();   // читаем ДО других вызовов
            char buf[160];
            snprintf(buf, sizeof(buf), "NIM_ADD failed err=%lu cbSize=%u IL=%s",
                     (unsigned long)err, (unsigned)g_nid.cbSize, IntegrityLevelName());
            LogLine(buf);
            // UIPI: lower-IL процесс не может обратиться к Explorer (Medium IL).
            // Ошибка 5 = ACCESS_DENIED. Это единственная причина, по которой
            // приложение "работает только от админа" — сам код привилегий не требует.
            if (err == ERROR_ACCESS_DENIED) {
                MessageBoxW(NULL, S()->msgTrayIconFail,
                            L"VolumeTray", MB_OK | MB_ICONWARNING);
            }
            return 0;
        }
        g_trayAdded = 1;
        g_nid.uVersion = NOTIFYICON_VERSION_4;
        if (!Shell_NotifyIconW(NIM_SETVERSION, &g_nid))
            LogLine("NIM_SETVERSION failed (fallback: v0)");
    } else {
        // Повторная регистрация (TaskbarCreated) — NIM_MODIFY.
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    }
    return 1;
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TRAYICON: {
        // NOTIFYICON_VERSION_4: uID в LOWORD(lp), событие в HIWORD(lp).
        // Для старой версии (без SETVERSION) событие было в LOWORD.
        // Проверяем оба формата. Скобки обязательны: инициализация переменной
        // внутри case без блока ломает switch в C++.
        WORD ev = (LOWORD(lp) == TRAY_UID) ? HIWORD(lp) : LOWORD(lp);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU || ev == WM_LBUTTONUP)
            ShowMenu();
        return 0;
    }
    case WM_TRAYWORK: {
        // Обработка события мыши, переданного из hook (PostMessage).
        // Здесь можно делать «тяжёлые» проверки — это message loop, не hook.
        EventRec* rec = (EventRec*)lp;
        if (!rec) return 0;
        int passed = rec->handled, sent = 0;
        // MSLLHOOKSTRUCT.pt — экранные координаты в той же системе, что и
        // GetMonitorInfoW/WindowFromPoint для shell. Делить на dpif/96 нельзя:
        // при 150% масштабании точка уходит за границу монитора (y=2120 > 1440),
        // hit-test не проходит и громкость не меняется.
        POINT p = rec->pt;
        if (passed) {
            if (rec->event == WM_MBUTTONUP) {
                // Mute только над пустым местом ПОЛОСЫ ТАСКБАРА: вне полосы
                // (пустой экран, окна приложений) средняя кнопка не наша;
                // над кнопкой таскбара (UIA-цепь до корня «Taskbar») нажатие
                // уходит самой кнопке — мы не вмешиваемся. Проверка здесь,
                // в message loop: COM может быть медленным.
                if (g_middleMute && IsShellTaskbarAt(p) && !IsTaskbarButtonAt(p))
                    sent = SendVolumeKey(VK_VOLUME_MUTE);
            } else {
                // Скорость = число нажатий на одно движение колеса.
                // Реверс (галочка) меняет направление громкости. Знак скорости тоже
                // инвертирует, поэтому два знака складываются через XOR.
                int n = g_speed < 0 ? -g_speed : g_speed;
                if (n == 0) n = 1;   // «0» — это один шаг, а не «ничего не отправлять»
                int inverted = ((g_speed < 0) ^ (g_reverse != 0)) ? 1 : 0;
                WORD vk = (rec->delta > 0) ? VK_VOLUME_UP : VK_VOLUME_DOWN;
                if (inverted) vk = (rec->delta > 0) ? VK_VOLUME_DOWN : VK_VOLUME_UP;
                for (int i = 0; i < n; i++) {
                    int r = SendVolumeKey(vk);
                    if (r == 0) break;   // SendInput отказал — не крутим дальше
                    sent += r;
                }
            }
        }
        if (g_debug) {
            char buf[128];
            snprintf(buf, sizeof(buf),
                     "event=%X pt=%ld,%ld passed=%d sent=%u swallow=%d",
                     rec->event, p.x, p.y, passed, sent,
                     (rec->event != WM_MBUTTONUP && passed && g_swallow) ? 1 : 0);
            LogLine(buf);
        }
        free(rec);
        return 0;
    }
    case WM_UPDATEINFO: {
        // Результат фоновой проверки обновлений (из потока UpdateCheckThread).
        // ui == NULL — сброс: релиза новее нет, очистить устаревший пункт.
        UpdateInfo* ui = (UpdateInfo*)lp;
        if (g_update) free(g_update);
        g_update = ui;
        return 0;
    }
    case WM_THEMECHANGE:
        // Пользователь переключил тёмную/светлую тему — переприменить к меню.
        ApplyAppThemeMode();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_FULL:  g_fullscreen ^= 1; SaveSetting(L"Fullscreen", g_fullscreen); break;
        case IDM_MUTE:  g_middleMute ^= 1; SaveSetting(L"MiddleMute", g_middleMute); break;
        case IDM_REVERSE: g_reverse ^= 1; SaveSetting(L"Reverse", g_reverse); break;
        case IDM_SWALLOW: g_swallow ^= 1; SaveSetting(L"Swallow", g_swallow); break;
        case IDM_UPDATE:
            DoSelfUpdate();
            break;
        case IDM_LOGIN: SetLoginInRegistry(GetLoginFromRegistry() ? 0 : 1); break;
        case IDM_EXIT:  PostMessageW(hWnd, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_TIMER:
        // Watchdog: Windows может ТИХО снять LL-хук по LowLevelHooksTimeout
        // (g_hHook при этом остаётся non-NULL, узнать о снятии нельзя) —
        // поэтому периодически переустанавливаем принудительно.
        if (g_hHook) {
            UnhookWindowsHookEx(g_hHook);
            g_hHook = NULL;
            InstallHook();
            // Логируем только фактическую неудачу переустановки: hook мог быть
            // тихо снят по LowLevelHooksTimeout, и узнать об этом нельзя.
            if (!g_hHook && g_debug) LogLine("hook watchdog: reinstall failed");
        } else {
            InstallHook();
        }
        return 0;
    case WM_CLOSE:
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        KillTimer(hWnd, IDT_HOOKRETRY);
        if (g_hIcon) { DestroyIcon(g_hIcon); g_hIcon = NULL; }
        DestroyWindow(hWnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        if (msg == g_uTaskbarCreated) { AddTrayIcon(); return 0; }
    }
    return DefWindowProcW(hWnd, msg, wp, lp);
}

// Размер иконки, который выбирает shell для области уведомлений: зависит от DPI.
// При 100% (96 dpi) классически это 16 px, Windows 11 рисует 32 px (физические).
static int GetShellIconSize(void)
{
    int dpi = 96;
    HDC dc = GetDC(NULL);
    if (dc) {
        dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    int sz = 16 * dpi / 96;
    // Windows 11 shell использует физические 32 px при 100%; держаем минимум 32.
    if (sz < 32) sz = 32;
    if (sz > 256) sz = 256;
    return sz;
}

static void LoadIconAndTray(void)
{
    // Размер, который реально нужен трю: Windows сама выбирает запись из .ico по
    // DPI. Если бы в .ico была только одна большая запись, shell масштабировал бы
    // её вниз и иконка выглядела «странно» — размытой/срезанной. Поэтому app.ico
    // содержит все размеры от 16 до 256, а LoadIconW по group-ресурсу подбирает
    // ближайшую запись к нужному размеру.
    int best = g_shellIconSize;

    HRSRC hRes = FindResourceW(g_hInst, MAKEINTRESOURCEW(IDI_APPICON), RT_GROUP_ICON);
    if (hRes) {
        HGLOBAL hg = LoadResource(g_hInst, hRes);
        BYTE* grp = (BYTE*)LockResource(hg);
        if (grp) {
            // ICONGROUPHEADER: DWORD reserved, WORD count, WORD type.
            // count — на offset 4 (проверено на app.ico), а не 2.
            WORD count = *(WORD*)(grp + 4);          // ICONGROUPHEADER.count
            int bestArea = 0x7fffffff;
            char bestDesc[16] = "";
            for (WORD i = 0; i < count; i++) {
                BYTE* e = grp + 6 + 14 * i;          // IcoDirEntry в группе: 14 байта
                int w = e[0] ? e[0] : 256;
                int h = e[1] ? e[1] : 256;
                int area = (w - best) * (w - best) + (h - best) * (h - best);
                if (area < bestArea) {
                    bestArea = area;
                    snprintf(bestDesc, sizeof(bestDesc), "%dx%d", w, h);
                }
            }
            // Логируем только итоговый выбор: иначе 9 строк «icon pick»,
            // и последняя — не тот размер, который LoadIconW реально возьмёт.
            if (bestDesc[0]) {
                char buf[64];
                snprintf(buf, sizeof(buf), "icon pick %s for shell %d", bestDesc, best);
                LogLine(buf);
            }
        }
    }

    HICON hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(IDI_APPICON));
    if (!hIcon) hIcon = LoadIcon(NULL, IDI_APPLICATION); // fallback
    if (hIcon) {
        g_hIcon = hIcon;
        g_nid.hIcon = hIcon;
        AddTrayIcon();
    } else {
        LogLine("LoadIconW(IDI_APPICON) failed");
    }
}

// ------------------------------------------------------------------ main -----

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int)
{
    g_hInst = hInst;
    DetectLanguage();   // язык меню/сообщений — до любых MessageBox
    // DPI awareness задаётся manifest-ом (PerMonitorV2). SetProcessDPIAware()
    // здесь не нужен: он делает процесс System-DPI-aware, и координаты hook
    // (физические пиксели) снова расходятся с виртуализированными.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();  // fallback для старых версий Windows
    }

    // Local\ (per-session) не требует привилегий, в отличие от Global\-namespace.
    g_hMutex = CreateMutexW(NULL, TRUE, L"Local\\" APP_NAME L".singleinstance");
    if (!g_hMutex) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_hMutex);
        // Второй экземпляр: не молча выходим, а сообщаем, что уже запущено.
        MessageBoxW(NULL, S()->msgAlreadyRunning,
                    L"VolumeTray", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    GetModuleFileNameW(NULL, g_exePath, MAX_PATH);
    lstrcpyW(g_iniPath, g_exePath);
    // точка берётся только после последнего сепаратора — иначе путь с '.'
    // в имени папки портится
    WCHAR* sep = wcsrchr(g_iniPath, L'\\');
    WCHAR* dot = sep ? wcsrchr(sep, L'.') : NULL;
    if (dot) *dot = 0;
    lstrcatW(g_iniPath, L".ini");

    // Остатки самообновления: exe прошлой версии под именем .old
    WCHAR stalePath[MAX_PATH];
    wsprintfW(stalePath, L"%s.old", g_exePath);
    DeleteFileW(stalePath);

    // Fallback: пробуем записать маркер в папку exe; если нельзя
    // (например Program Files) — ini в %APPDATA%\VolumeTray.ini
    HANDLE marker = CreateFileW(g_iniPath, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    if (marker == INVALID_HANDLE_VALUE) {
        WCHAR appdata[MAX_PATH];
        if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
            lstrcatW(appdata, L"\\VolumeTray.ini");
            lstrcpyW(g_iniPath, appdata);
        }
    } else {
        CloseHandle(marker);
    }

    LoadSettings();

    {
        char buf[128];
        snprintf(buf, sizeof(buf), "started IL=%s elevated=%d",
                 IntegrityLevelName(), IsProcessElevated());
        LogLine(buf);
    }

    // Если процесс не повышен — просим повышение и выходим: в повышенном
    // процессе UIPI не мешает Shell_NotifyIcon. Без повышения приложение
    // физически не может добавить иконку (NIM_ADD err=5), поэтому попытка
    // "работать как обычно" бессмысленна.
    if (!IsProcessElevated()) {
        if (SelfElevate()) {
            LogLine("self-elevate requested, exiting");
            if (g_hMutex) { CloseHandle(g_hMutex); g_hMutex = NULL; }
            return 0;
        }
        LogLine("self-elevate failed");
        // Продолжаем без повышения: часть функций (хук, колесо) работает,
        // но иконка в трее не появится. Пользователь видит причину в сообщении.
    }

    g_shellIconSize = GetShellIconSize();

    // COM для UI Automation (отличие кнопок таскбара от пустого места): STA
    // в главном потоке; вызовы UIA происходят в WndProc (message loop).
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    g_uTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"VolumeTrayHiddenWnd";
    if (!RegisterClassW(&wc)) { LogLine("RegisterClassW failed"); return 0; }

    // Скрытое top-level окно: на message-only (HWND_MESSAGE) не приходит
    // TaskbarCreated (HWND_BROADCAST — только top-level) и не работает
    // SetForegroundWindow. Окно не показываем: ShowWindow не вызываем,
    // размеры 0.
    g_hWnd = CreateWindowExW(0, wc.lpszClassName, APP_NAME, WS_OVERLAPPED,
                             0, 0, 0, 0, NULL, NULL, hInst, NULL);
    if (!g_hWnd) { LogLine("CreateWindowExW failed"); return 0; }

    // Тема меню (тёмная/светлая) по теме системы; наблюдатель — на смену темы.
    LoadThemeApis();
    ApplyAppThemeMode();
    CreateThread(NULL, 0, ThemeWatchThread, NULL, 0, NULL);

    LoadIconAndTray();

    InstallHook();

    // Проверка обновлений: отдельный поток, первый вопрос через минуту после
    // запуска, далее раз в час. Message loop не блокирует.
    CreateThread(NULL, 0, UpdateCheckThread, NULL, 0, NULL);

    // MSG loop (нужен и для WH_MOUSE_LL, и для меню)
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_hHook) UnhookWindowsHookEx(g_hHook);
    if (g_hIcon) { DestroyIcon(g_hIcon); g_hIcon = NULL; }
    if (g_hMutex) { CloseHandle(g_hMutex); g_hMutex = NULL; }
    return 0;
}
