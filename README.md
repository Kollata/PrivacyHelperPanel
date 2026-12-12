# PrivacyHelper Panel

English | [简体中文](README-ZH.md)

**A lightweight Windows privacy screen with a modern Tauri 2 + Vue 3 control panel — keep your PC and remote desktop sessions active while protecting your physical displays.**

PrivacyHelper Panel extends the Win32 `PrivacyHelper` overlay with a **dual-process Sidecar architecture**:
- **`PrivacyHelper.exe`** (Core Engine, `uiAccess="true"`): Covers all physical displays, excludes the overlay from supported capture paths (`WDA_EXCLUDEFROMCAPTURE`), covers Windows Shell UI (`ZBID_UIACCESS`), blocks local physical mouse/keyboard input, and hides the local cursor.
- **`PrivacyHelperPanel.exe`** (Control Panel, standard privileges): A Tauri 2 + Vue 3 UI with a tray glass popover. It stays visible and clickable in remote sessions while talking to the core via Named Pipe (`\\.\pipe\PrivacyHelperIPC`) and `%LOCALAPPDATA%\PrivacyHelper\PrivacyHelper.cfg`.

## Features

- **Sidecar Isolation & Remote Friendly:** Keeps WebView2 out of `uiAccess="true"` and avoids watchdog risks while allowing remote users to operate the panel normally.
- **Multi-Monitor & 9 Built-in Backgrounds:** Per-Monitor DPI v2 support with Pure Black (`#000`), Nord, Aurora, Forest, Sunset, V+ Sakura Dark, Foundation Blue, Catppuccin Mocha, Rosé Pine, plus custom PNG/JPG/BMP images.
- **Cohesive Theme & Topology Preview:** Dynamic color matching or curated dark presets synced with the tray popover, plus Physical vs. Remote display preview.
- **Input & Cursor Isolation:** Blocks non-injected physical mouse/keyboard events (`WH_MOUSE_LL` / `WH_KEYBOARD_LL`) and hides the cursor via Magnification API (`magnify`, default) or `replace`.
- **5 Customizable Global Hotkeys:** Panel-hosted global toggle (`Ctrl + Alt + F9` default) plus core exit (`F12`), mouse (`F11`), keyboard (`F10`), and cursor (`F8`) hotkeys — recordable in UI with 1s hot reload.
- **Doctor & Diagnostics:** Single-instance guard, 10s test (`-r test`), injection tests (`-r mousetest` / `-r keyboardtest`), cursor restore (`-r restorecursor`), 1MB log rotation, and elevated installer (`install_privacyhelper.ps1`).

## Build from Source

Requires Windows 10 2004+ / Windows 11, MSVC Build Tools (x64) + Windows SDK, Node.js LTS, and Rust (`stable-msvc`).

Run `release.ps1` in **Developer PowerShell for VS (x64)**:
~~~powershell
powershell -ExecutionPolicy Bypass -File .\release.ps1 -Version v0.4.0
~~~

## License

Copyright (C) 2026 Kollata. Licensed under the [GNU General Public License v3.0 or later](LICENSE).