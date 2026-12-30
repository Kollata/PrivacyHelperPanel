# PrivacyHelper Panel

English | [简体中文](README-ZH.md)

**A lightweight Windows privacy screen with a modern Tauri 2 + Vue 3 control panel — keep your PC and remote desktop sessions active while protecting your physical displays.**

PrivacyHelper Panel extends the Win32 `PrivacyHelper` overlay with a **Sidecar isolation architecture** (plus an automatic UIAccess fallback service for Windows 11 26H2+ builds):
- **`PrivacyHelper.exe`** (Core Engine, `uiAccess="true"`): Covers all physical displays, excludes the overlay from supported capture paths (`WDA_EXCLUDEFROMCAPTURE`), covers Windows Shell UI (`ZBID_UIACCESS`), blocks local physical mouse/keyboard input, and hides the local cursor.
- **`PrivacyHelperPanel.exe`** (Control Panel, standard privileges): A Tauri 2 + Vue 3 UI with a tray glass popover. It stays visible and clickable in remote sessions while talking to the core via Named Pipe (`\\.\pipe\PrivacyHelperIPC`) and `%LOCALAPPDATA%\PrivacyHelper\PrivacyHelper.cfg`.
- **`PrivacyHelperElevator.exe`** (On-Demand Fallback Service, `LocalSystem`): Zero overhead on healthy builds; when systems such as Windows 11 26H2 (`Build 26300`) strip `TokenUIAccess` during normal launch and drop the overlay to `Band 1`, it relaunches the core into the caller's interactive session with `TokenUIAccess=1` (`Band 2`) using a closed mode allowlist and hardened named pipe (usable by standard non-admin users once installed).

## Features

- **Sidecar Isolation & Remote Friendly:** Keeps WebView2 out of `uiAccess="true"` and avoids watchdog risks while allowing remote users to operate the panel normally.
- **Multi-Monitor & 9 Built-in Backgrounds:** Per-Monitor DPI v2 support with Pure Black (`#000`), Nord, Aurora, Forest, Sunset, V+ Sakura Dark, Foundation Blue, Catppuccin Mocha, Rosé Pine, plus custom PNG/JPG/BMP images and local wallpaper history presets.
- **Cohesive Theme & Topology Preview:** Dynamic color matching or curated dark presets synced with the tray popover, plus Physical vs. Remote (live host desktop wallpaper) preview.
- **Input & Cursor Isolation:** Blocks non-injected physical mouse/keyboard events (`WH_MOUSE_LL` / `WH_KEYBOARD_LL`) and hides the cursor via Magnification API (`magnify`, default) or `replace`.
- **5 Customizable Global Hotkeys:** Panel-hosted global toggle (`Ctrl + Alt + F9` default) plus core exit (`F12`), mouse (`F11`), keyboard (`F10`), and cursor (`F8`) hotkeys — recordable in UI with 1s hot reload.
- **Doctor & One-Click Install:** 5-point Environment Doctor (including `PrivacyHelperElevator` service checks and `Band != 2` dashboard warning), 10s test (`-r test`), injection tests (`-r mousetest` / `-r keyboardtest`), cursor restore (`-r restorecursor`), 1MB log rotation (`%TEMP%\PrivacyHelper.log` & `C:\ProgramData\PrivacyHelper\Elevator.log`), and double-click `Install_PrivacyHelper.bat` / `install_privacyhelper.ps1` (Common Desktop shortcut compatible with Win11 Administrator Protection).

## Uninstall

1. Press `Ctrl + Alt + F12` to exit any active overlay and close the panel.
2. In an elevated PowerShell prompt, stop and delete the fallback service:
~~~powershell
Stop-Service PrivacyHelperElevator -Force -ErrorAction SilentlyContinue
sc.exe delete PrivacyHelperElevator
~~~
3. Remove `C:\Program Files\PrivacyHelper`, `C:\ProgramData\PrivacyHelper`, and the Public Desktop `PrivacyHelper.lnk` shortcut (optionally remove `%LOCALAPPDATA%\PrivacyHelper` to clear user config and preset cache).

## Build from Source

Requires Windows 10 2004+ / Windows 11, MSVC Build Tools (x64) + Windows SDK, Node.js LTS, and Rust (`stable-msvc`).

Run `release.ps1` in **Developer PowerShell for VS (x64)**:
~~~powershell
powershell -ExecutionPolicy Bypass -File .\release.ps1 -Version v0.4.3
~~~

## License

Copyright (C) 2026 Kollata. Licensed under the [GNU General Public License v3.0 or later](LICENSE).