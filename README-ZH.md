# PrivacyHelper Panel

[English](README.md) | 简体中文

**轻量级 Windows 隐私屏工具（带现代化 Tauri 2 + Vue 3 控制面板）——让电脑与远程桌面保持运行，同时全面保护本地物理屏幕隐私。**

PrivacyHelper Panel 在原版 Win32 `PrivacyHelper` 的基础上扩展为 **Sidecar 隔离架构**（并内置 Windows 11 26H2+ UIAccess 兼容服务兜底）：
- **`PrivacyHelper.exe`（核心遮罩引擎，`uiAccess="true"`）：** 负责全屏物理遮罩、`WDA_EXCLUDEFROMCAPTURE` 捕获排除、覆盖开始菜单/任务栏（`ZBID_UIACCESS`）、拦截本地物理键鼠输入并隐藏本地光标。
- **`PrivacyHelperPanel.exe`（图形控制面板，普通权限）：** 基于 **Tauri 2 + Vue 3** 构建的现代界面与托盘毛玻璃浮窗，远控端正常可见可点，通过命名管道（`\\.\pipe\PrivacyHelperIPC`）与 `%LOCALAPPDATA%\PrivacyHelper\PrivacyHelper.cfg` 和核心双向通信。
- **`PrivacyHelperElevator.exe`（按需兜底服务，`LocalSystem`）：** 正常系统上零开销不介入；当 Windows 11 26H2（如 `Build 26300`）等环境剥夺常规启动的 `TokenUIAccess` 导致遮罩退化到 `Band 1` 时，自动按请求者交互会话注入 `TokenUIAccess=1` 重拉核心进入 `Band 2`（封闭指令白名单、防管道抢注，安装完成后普通标准用户日常运行无需管理员权限）。

## 功能特性

- **双进程隔离与远控友好：** 避免 WebView2 与 `uiAccess="true"` 权限冲突及看门狗连带强杀风险，同时远控端可正常操作面板。
- **多显示器覆盖与 9 款内置背景：** 适配多屏与高 DPI（Per-Monitor v2）；内置纯黑（`#000`）、Nord 极地蓝、极光蓝紫、森系深翠、落日琥珀、V+ 樱花暗夜、Foundation 蓝、Catppuccin Mocha、Rosé Pine，并支持本地图片与历史壁纸预设。
- **协调主题与双视角预览：** 支持壁纸自动配色或锁定协调暗色底，主窗口与托盘浮窗实时同步，支持「物理屏 / 远控端（真实系统壁纸）」双视角预览。
- **本地输入与光标隔离：** 拦截无 `INJECTED` 标志的物理键鼠事件；默认通过 Magnification API（`magnify`）隐藏本地光标，不影响远控重连。
- **5 组可录制全局热键：** 控制面板全局启停热键（默认 `Ctrl + Alt + F9`），与退出（`F12`）、鼠标（`F11`）、键盘（`F10`）、光标（`F8`）均支持 UI 内录制、冲突检测与 1 秒热生效。
- **环境自检与一键安装：** 5 项自检（含 `PrivacyHelperElevator` 服务状态与 `Band != 2` 降级强提醒）、10 秒安全测试（`-r test`）、键鼠注入诊断（`-r mousetest` / `-r keyboardtest`）、紧急光标恢复（`-r restorecursor`）、1MB 日志轮转（`%TEMP%\PrivacyHelper.log` 与 `C:\ProgramData\PrivacyHelper\Elevator.log`），以及双击 `Install_PrivacyHelper.bat` / `install_privacyhelper.ps1` 一键提权安装签名（公共桌面快捷方式适配 Win11 管理员保护）。

## 卸载清理

1. 按 `Ctrl + Alt + F12` 退出核心遮罩并关闭控制面板。
2. 以管理员身份运行 PowerShell 停止并移除辅助服务：
~~~powershell
Stop-Service PrivacyHelperElevator -Force -ErrorAction SilentlyContinue
sc.exe delete PrivacyHelperElevator
~~~
3. 删除 `C:\Program Files\PrivacyHelper`、`C:\ProgramData\PrivacyHelper` 与公共桌面 `PrivacyHelper.lnk` 快捷方式（如需清理个人配置与预设缓存，可一并删除 `%LOCALAPPDATA%\PrivacyHelper`）。

## 从源码构建

需要 Windows 10 2004+ / Windows 11、MSVC 生成工具 (x64) + Windows SDK、Node.js LTS 与 Rust (`stable-msvc`)。

打开 **Developer PowerShell for VS (x64)**，在仓库根目录运行即可自动编译、打包、提交并推送发布：
~~~powershell
powershell -ExecutionPolicy Bypass -File .\release.ps1 -Version v0.4.3
~~~

## 许可证

版权所有 (C) 2026 Kollata。本项目采用 [GNU 通用公共许可证第 3 版或更高版本](LICENSE) 授权。