# VolumeTray

**English** | [Русский](README.md)

A small Windows utility (no console window — a hidden window plus a tray icon).

## What it does

- **Mouse wheel over the taskbar** — changes the volume of the current default output device (Bluetooth / USB Audio / HDMI monitor). Works on secondary taskbars too (`Shell_SecondaryTrayWnd`); the taskbar is detected by window class or by the band between the work area and the monitor edge.
- **Middle mouse button over the taskbar** — mute, but only over **empty space**: over taskbar buttons (app buttons, Start, Search, tray icons) the click passes through to the button itself, exactly as in Windows itself. At the window level buttons and empty space are indistinguishable (`WindowFromPoint` returns shell classes for both), so the difference is made through **UI Automation**: over a button the chain up to the `Taskbar` root contains a `ControlType.Button` element, over empty space it does not. The `WM_MBUTTONDOWN`/`WM_MBUTTONUP` pair is **never** swallowed: symmetric pass-through cannot leave the shell stuck in the "button pressed" state (v1.0.0 swallowed only the UP — with the middle button on taskbar icons, mouse and keyboard input through the shell froze).
- **Under a fullscreen application** — works when fullscreen mode is enabled (on by default). Shell windows (`Progman`, `WorkerW`, `Shell_TrayWnd`, `CoreWindow`, etc.) and maximized windows (`IsZoomed`) do not count as fullscreen.
- Volume is changed via `SendInput` with the system keys `VK_VOLUME_UP` / `VK_VOLUME_DOWN` / `VK_VOLUME_MUTE`, so Windows shows its own OSD indicator and applies the change to the system default device. There is no custom mixer or volume API in the code.
- The horizontal wheel (`MS_HWHEEL`) is caught as well: the direction depends on the sign of `mouseData`.
- If the volume handled the event, it is **swallowed** (the hook returns `1`, `CallNextHookEx` is not called) — the application under the cursor never receives it. Without this, YouTube in fullscreen would also scroll the page and drop a row of tiles when you wheel over the taskbar. Turned off by the "Swallow wheel" checkmark (`Swallow`). The wheel is an event without a down/up pair, so swallowing it is safe; the middle button pair is not swallowed anymore — it passes through symmetrically (see above).

## Tray menu

Opens with the right button, the context-menu key, or the left button on the icon:

- **Update available: vX.Y.Z** — appears at the top of the menu only when a release newer than the current version is out on GitHub; clicking it downloads the release asset, replaces the running exe in place and restarts the app (see "Updates via GitHub").
- **Work in fullscreen mode** — toggles `Fullscreen`.
- **Middle-click on taskbar — Mute** — toggles `MiddleMute`.
- **Speed** — submenu `-6 … +6`, toggles `Speed` (checkmark on the current value).
- **Reverse wheel** — toggles `Reverse` (checkmark).
- **Swallow wheel (don't pass to system)** — toggles `Swallow` (checkmark). Wheel only: the middle-button pair is not swallowed (see above).
- **Start with Windows** — the `VolumeTray` value in `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
- **Exit** — removes the icon and terminates the process.

Menu items show the current state with checkmarks. After the taskbar is recreated (`TaskbarCreated`) the icon is added again.

The menu and message language follows the Windows language (see "Localization").

## Menu theme and Z-order

The menu color follows the system theme: with the dark theme (`AppsUseLightTheme=0`
in `HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize`) the menu
is drawn dark (like system menus); with the light theme it stays light as before.
Classic HMENU menus are drawn light by default even under a dark system theme,
so the dark look is enabled through undocumented uxtheme.dll ordinals:
`SetPreferredAppMode` (135), `AllowDarkModeForWindow` (136), `FlushMenuThemes`
(133) — builds 19041 and later. Theme switches are followed live by a
`RegNotifyChangeKeyValue` watcher thread (`WM_THEMECHANGE`).

The Win11 flyout (the «^» panel) and the taskbar are topmost windows and draw
themselves above a normal menu, hiding the "Exit" item. The menu window
(`#32768`) is created inside `TrackPopupMenuEx` and is not an owned popup of
the owner, so the owner's topmost state does not affect it: while the menu is
open, a helper thread lifts the menu window into the topmost band
(`MenuLiftThreadProc`).

## Settings

An INI file next to the exe (`VolumeTray.ini`, the path is built from the exe path):

```ini
[Settings]
Fullscreen=1
MiddleMute=1
Speed=0
Reverse=0
Swallow=1
Debug=1
```

Values are read at startup and saved when toggled in the menu. Defaults for `Fullscreen`, `MiddleMute` and `Swallow` are `1`, for `Speed` and `Reverse` — `0`. `Debug=1` — log every mouse event to `VolumeTray.log` next to the exe (fallback: `%APPDATA%`): point, whether the taskbar check passed, the `SendInput` result, whether the event was swallowed, `0` by default.

`Speed` — the number of key presses per wheel notch, from `-6` to `+6`. `0` means **one step** (a value of 0 cannot mean "send nothing", so `n == 0 → n = 1`); the sign of `Speed` inverts the direction. `Reverse=1` — the "Reverse wheel" checkmark in the menu, changes the direction independently of the `Speed` sign; the two signs combine via XOR (`WM_TRAYWORK`, [main.cpp:860](main.cpp#L860)).

`Swallow=1`: the decision whether to swallow the event is made **in the hook** (only read-only checks there — `MonitorFromPoint`/`GetMonitorInfo`/`WindowFromPoint`/`GetClassName`/`GetForegroundWindow`, no messages to other processes), while sending the keys stays in the message loop. Trade-off: the event is swallowed before it is sent, so if `SendInput` fails (UIPI, Low IL) the scroll never reaches the application — untick the checkmark if in doubt.

## Localization

The UI language is determined by the Windows language of the current user
(`GetUserDefaultUILanguage`, fallback — `GetSystemDefaultUILanguage`): primary
language Russian (`LANG_RUSSIAN`) → Russian strings, otherwise English. There
is no separate language setting — the interface always follows the system. All
menu and message strings are stored as ru/en pairs in `main.cpp` (`UiStrings`,
`kRu`/`kEn`).

## Updates via GitHub

A background thread checks the repository's
[releases/latest](https://docs.github.com/rest/releases/releases#get-the-latest-release)
(`api.github.com/repos/demoonk/VolumeTray/releases/latest`) via WinINet: the
first request — one minute after startup, then **once an hour**. The release
`tag_name` is compared with `APP_VERSION` in [main.cpp](main.cpp) (numerically,
by `X.Y.Z`, an optional `v` prefix); if the release is newer, the tray menu
gains an "Update available: vX.Y.Z" item: clicking it downloads the new release asset, replaces the exe in place and restarts the app; the old exe stays next to it as `VolumeTray.exe.old` until the next start.

- Network/parsing errors are silent: with `Debug=1` they are logged (`update check: ...`),
  the menu item simply does not appear.
- The request is a read-only GET with 15 s timeouts and the User-Agent `VolumeTray/<version>`.
- When publishing a release, `APP_VERSION`/`APP_VERSION_W` in main.cpp must match
  the tag (`v<version>`), otherwise the check would compare the release with itself.

## Tray icon visibility (Windows 11)

On Windows 11 (24H2+) a new application's icon is hidden by default: it is only
in the overflow flyout (^), and the per-app "Other system tray icons" toggle is
off for new applications. Enable it: **Settings → Personalization → Taskbar →
Other system tray icons → VolumeTray → On** (or via `HKCU\Control
Panel\NotifyIconSettings` — a key with `ExecutablePath=...\VolumeTray.exe`,
`IsPromoted=1`, then restart Explorer). The process itself cannot "promote" the
icon — this is only a user setting.

## Tray icon

The final icon — [icons/make_icon_final.py](icons/make_icon_final.py) (Pillow only), the result is `icons/app.ico`, entries **16, 20, 24, 32, 40, 48, 64, 128, 256**, all PNG `colortype=6` (RGBA, alpha preserved).
Steps: glyph mask from the reference `icons/ref_new.png` (460×460, black outline on white) → outline fill (flood fill from the edge: whatever is not reachable from the edge is the glyph interior, otherwise on 16 px the 1 px lines are unreadable) → glyph color `GLYPH (198,154,240)` (light purple), transparent background → crop by alpha (glyph bbox 451×397 → 1:1 square with 8 px equal padding) → LANCZOS for all sizes. Previews: `icons/check_tray<N>.png`, grid — [icons/check_montage_final.png](icons/check_montage_final.png), outline/filled/square comparison — [icons/check_strip_ABC.png](icons/check_strip_ABC.png).

All sizes are required: the shell picks the entry by DPI itself. If the `.ico` had only one large entry, Windows would scale it down — hence the "strange" (blurry/cropped) icon effect.

**Where Windows gets this glyph from:** `imageres.dll` (785 icons), `shell32.dll` and `mmres.dll` (18) were searched — no match, the best IoU to the silhouette is 0.46 (these are just similar-area blobs, not a speaker). So the attached reference is a Windows 11 Fluent glyph that the XAML taskbar draws from SVG at render time; it does not lie in the system as an `.ico` resource with alpha, which is why the icon had to be redrawn.

Two bugs that made the icon look foreign were fixed:

1. **The resource name must be a number.** [app.rc](app.rc) says `101 ICON "icons\\app.ico"`, not `IDI_APPICON ICON ...`. `windres` stores the resource name as a UTF-16LE string: a symbolic name is stored under the name `"IDI_APPICON"`, and `LoadIconW(hInst, MAKEINTRESOURCE(101))` does not find it → the application falls back to the system `IDI_APPLICATION`.
2. **The `count` field in `ICONGROUPHEADER`.** The structure is `DWORD reserved, WORD count, WORD type` — `count` is at offset **4**, not 2. Verified via `FindResourceExW`: `count@2 = 1`, `count@4 = 9`.

Verification (without manual PE parsing — Win32 API only):

```text
FindResourceEx(14,101) err=0
group count=9   16 20 24 32 40 48 64 128 256
```

## Why it "only works as admin"

This is **not** a privileges requirement of the code itself — it is UIPI. A process at a low integrity level (Low IL, `S-1-16-4096`) cannot talk to Explorer (Medium IL, `S-1-16-8192`), so `Shell_NotifyIconW(NIM_ADD)` returns `err=5` (`ERROR_ACCESS_DENIED`). The icon physically cannot appear without elevation.

Therefore in the code:

- at startup `started IL=<level> elevated=<0/1>` is logged;
- if the process is not elevated — elevation is requested via `ShellExecuteW(NULL, L"runas", ...)` (a documented verb; the UAC prompt appears and this is expected) and the current instance exits. **If the user declines elevation, the code keeps working without it**: the hook and the wheel work, but the icon will not appear — an explanatory window says so;
- on `NIM_ADD err=5` a message with the explanation is shown, not a silent failure;
- "Start with Windows": if the process is already elevated — the direct path is written; otherwise the wrapper `rundll32 shell32,ShellExecByPath -runas "<exe>"`, which requests elevation at logon.

Integrity levels (`S-1-16-*`): 0 Untrusted, 4096 Low, 8192 Medium, 12288 High, 16384 System. `IsProcessElevated()` checks sub-authority 544 (`S-1-5-32-544`) in `TokenUser`, `TokenElevationType == TokenElevationTypeFull` and `TokenGroups` (skipping `SE_GROUP_USE_FOR_DENY_ONLY`).

## Build

w64devkit. The icon comes from a resource: `app.rc` → `101 ICON "icons\\app.ico"` (the file `icons\app.ico` must exist; in a `.rc` the path is a C string, so the separator is written as `\\`: in `icons\app.ico` the sequence `\a` turns into BEL and windres will not open the file). Typical build commands:

```bat
windres app.rc -O coff -o app.res
g++ -O2 -s -mwindows -municode -DUNICODE -D_UNICODE -Wall -finput-charset=UTF-8 main.cpp app.res -o VolumeTray.exe -lshell32 -luser32 -lgdi32 -ladvapi32 -lwininet
```

`-mwindows` is needed to avoid a console; `-municode` and `-DUNICODE -D_UNICODE` are required for MinGW (`wWinMain` and `MAKEINTRESOURCE`); `shell32` — for `Shell_NotifyIconW`; `wininet` — for the update check. `-finput-charset=UTF-8` — the sources are UTF-8 without BOM; the flag makes wide `L""` literals (menu, messages) identical on any toolchain and locale, not just MinGW by default. `_WIN32_WINNT`/`WINVER = 0x0A00` are set explicitly in main.cpp: in some MinGW builds (e.g. winlibs UCRT) the defaults are lower, and `SetProcessDpiAwarenessContext`/`GetCurrentProcessToken` are not declared. The ready-made script — [build.bat](build.bat) (needs w64devkit or MinGW-w64 on PATH; builds into `build\VolumeTray.exe`).

**Note about GCC 15/16 (WinLibs).** These mingw-w64 builds unconditionally pick up `default-manifest.o` (a `longPathAware`/`asInvoker` manifest) through the `if-exists(default-manifest.o)` token of the `*endfile` spec. Together with our manifest from `app.res` that yields **two** type-24 (RT_MANIFEST) resources with ID 1 and the linker warning `.rsrc merge failure: multiple non-default manifests` — while GNU ld still exits with code 0, and both manifests end up in the exe. [build.bat](build.bat) therefore generates a local specs file from `g++ -dumpspecs`, removes the `default-manifest.o` token from it and passes it via `-specs=`; on older MinGW/w64devkit the replacement is a no-op. Details: [psxrecomp#811](https://github.com/RetroPortingToolKit/psxrecomp/issues/811), [AnyPS5#22466](https://github.com/boykopovar/AnyPS5/pull/22466).

## Single instance

At startup a mutex `Local\VolumeTray.singleinstance` is created (per-session, no privileges needed). If it already exists — the second instance shows "VolumeTray is already running" and exits.

## What was verified against Microsoft Learn before coding

| Decision in code | Source (Learn) |
| --- | --- |
| If the hook returns a non-zero value and does **not** call `CallNextHookEx`, the event is not passed further down the chain — this is how the scroll is swallowed when the volume handled it (`Swallow=1`, the decision is made in `VolumeWillHandle`) | [LowLevelMouseProc → Return value](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelmouseproc) |
| The `WM_MBUTTONDOWN`/`WM_MBUTTONUP` pair is swallowed symmetrically: the decision is made on press (DOWN/DBLCLK) and reused on release (UP); an "orphaned" UP is not swallowed; the wheel (an event without a pair) is swallowed as before | [LowLevelMouseProc → Return value](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelmouseproc) |
| `hMod = NULL` for `WH_MOUSE_LL`, the hook lives in the installer's thread, a message loop is needed, removal via `UnhookWindowsHookEx` | [SetWindowsHookExW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowshookexw) |
| The hook must return within a few ms; exceeding `LowLevelHooksTimeout` (`HKCU\Control Panel\Desktop`, max 1000 ms since 1709) causes the hook to be **silently removed without a call** — hence the `WM_TIMER` watchdog + reinstall | [LowLevelMouseProc](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelmouseproc), [Hooks Overview](https://learn.microsoft.com/en-us/windows/win32/winmsg/about-hooks) |
| `pt` — per-monitor screen coordinates; `mouseData` (high word) = wheel delta, `WHEEL_DELTA` = 120, sign — direction; `LLMHF_INJECTED` / `LLMHF_LOWER_IL_INJECTED` | [MSLLHOOKSTRUCT](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-msllhookstruct), [WM_MOUSEWHEEL](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-mousewheel) (horizontal wheel — `MS_HWHEEL`, same delta) |
| `SendInput`: `cbSize == sizeof(INPUT)`; UIPI — injection is only allowed into processes with equal or lower IL, and the failure is **not reflected** in the return value/`GetLastError` | [SendInput](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput) |
| `cbSize == sizeof(NOTIFYICONDATAW)`, `version = 0` on the first `NIM_ADD`, then `NIM_SETVERSION`; `NIF_*` select the significant fields; `NIM_MODIFY` only after a successful `NIM_ADD`; `NIM_DELETE` at exit; focus is returned with `NIM_SETFOCUS` after the menu | [Shell_NotifyIconW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyiconw), [NOTIFYICONDATAW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-notifyicondataw), [The Taskbar](https://learn.microsoft.com/en-us/windows/win32/shell/taskbar) |
| `TaskbarCreated` — a message registered by the shell (`RegisterWindowMessageW`, id 0xC000–0xFFFF, the same in all processes); receiving it => add the icon again (also on DPI change in Windows 10) | [The Taskbar → Taskbar Creation Notification](https://learn.microsoft.com/en-us/windows/win32/shell/taskbar), [RegisterWindowMessageW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerwindowmessagew) |
| Taskbar hit-test: `ABM_GETTASKBARPOS` describes **only the primary** taskbar, so for secondary monitors the band is computed as `rcMonitor − rcWork` | [SHAppBarMessage](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shappbarmessage), [GetMonitorInfoW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getmonitorinfow), [MonitorFromPoint](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-monitorfrompoint), [WindowFromPoint](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-windowfrompoint), [GetAncestor](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getancestor) |
| Fullscreen mode is determined via `GetForegroundWindow` + the window rect against `rcMonitor`, not via `WS_EX_FULLSCREEN`: the style `0x8000` is **absent** from the Learn list of extended styles | [Extended Window Styles](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles), [GetForegroundWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getforegroundwindow) |
| Integrity level for UIPI diagnostics (`NIM_ADD err=5`): `TOKEN_MANDATORY_LABEL.Label` (not `Sid`), buffer = structure + room for the SID, otherwise `err=122`; `GetSidSubAuthorityCount` returns `PUCHAR` (the count), the last value is obtained as `GetSidSubAuthority(sid, *count - 1)` | [GetTokenInformation](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-gettokeninformation), [TOKEN_MANDATORY_LABEL](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-token_mandatory_label), [TOKEN_INFORMATION_CLASS](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ne-winnt-token_information_class), [GetSidSubAuthorityCount](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-getsidsubauthoritycount), [GetSidSubAuthority](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-getsidsubauthority) |
| `IsUserAnAdmin` is not used: Learn calls it an outdated wrapper around `CheckTokenMembership` and recommends talking to the token directly | [IsUserAnAdmin](https://learn.microsoft.com/en-us/windows/win32/api/shlobj_core/nf-shlobj_core-isuseranadmin) |
| Window/desktop check: `UOI_NAME 2`, `UOI_TYPE 3`, `UOI_FLAGS 1`, `UOI_IO 6` ("does the object receive user input"); in MinGW `USEROBJECTFLAGS` = `fInherit/fReserved/dwFlags` (no `fRead`/`fWrite`) — the `Default` desktop: `UOI_IO = 1`, i.e. input reception is not blocked | [GetUserObjectInformationW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getuserobjectinformationw), [USEROBJECTFLAGS](https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-userobjectflags), [SetUserObjectInformationW](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setuserobjectinformationw) |
| `GetLastError` is read immediately after the failed call (some functions reset the code on success) — the `NIM_ADD err=5` error was captured before other calls | [GetLastError](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-getlasterror) |
| The watchdog is built on `WM_TIMER` (`lpTimerFunc = NULL`) with id `IDT_HOOKRETRY`; only an actual reinstall failure is logged | [SetTimer](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-settimer) |

## What was taken from Volume2 (irzyxa/Volume2)

The Volume2 repository **does not contain source**: there are no C/C++ sources there — only `Docs`, `History.txt`, languages, skins and images (verified by the repository tree; the only PowerShell file is `Languages/ExportLng.ps1`). So the comparison was made against the documentation and changelog, not the code:

- `Docs/OSD Skin - Media OSD and Buttons.md` confirms: the OSD appears when media keys are pressed — exactly the mechanism our injection uses (`VK_VOLUME_UP/DOWN/MUTE`), so no custom mixer is needed.
- `History.txt` #389: the wheel over an application **button** changes that application's volume, over an **empty** taskbar spot — the system volume. We are deliberately limited to the empty area (per-app volume is outside the fixed scope).
- `History.txt` #373/#50: wheel lag on fast mice/touchpads is cured by the hook not doing work itself — our hook only copies the event and `PostMessage`s it.
- `History.txt` #424 and the "auto restart hooks" option (#512): the hook is reinstalled after sleep/hibernation — matches our watchdog.
- Middle-click mute exists in Volume2 as a separate feature — our implementation reproduces the behavior.
- `Docs/Skins - Colorization, previews and tray sizes.md`: tray icon sizes 16/20/24/32 px (32 by default) — taken into account when picking `icons\app.ico`.

## Verification environment limitation

In this sandbox the injection via `SendInput` does not reach the hook chain (`events=0 injected=0` in self-injection probes), and COM audio is unavailable (`CoCreateInstance → 0x80040154`), so the actual volume change cannot be measured here. Additionally, processes started from the harness have Low IL (`S-1-16-4096`) against Explorer's Medium IL (`S-1-16-8192`) — hence `NIM_ADD err=5`. The work must be verified in a regular interactive session: run `VolumeTray.exe`, wheel over the taskbar and press the middle button over the taskbar, then look at the `event=... passed=... sent=...` lines in the log with `Debug=1`.
