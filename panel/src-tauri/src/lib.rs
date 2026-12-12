use serde::{Deserialize, Serialize};
use std::fs::{self, OpenOptions};
use std::io::{Read, Write};
use std::path::PathBuf;
use std::process::Command;
use std::sync::{mpsc, Mutex, OnceLock};
use tauri::{
    menu::{MenuBuilder, MenuItemBuilder},
    tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent},
    Manager, PhysicalPosition, WindowEvent,
};

#[cfg(target_os = "windows")]
use std::os::windows::process::CommandExt;

const PIPE_PATH: &str = r"\\.\pipe\PrivacyHelperIPC";

fn def_toggle() -> String { "Ctrl+Alt+F9".into() }
fn def_exit() -> String { "Ctrl+Alt+F12".into() }
fn def_mouse() -> String { "Ctrl+Alt+F11".into() }
fn def_keyboard() -> String { "Ctrl+Alt+F10".into() }
fn def_cursor() -> String { "Ctrl+Alt+F8".into() }

#[derive(Serialize, Deserialize, Clone)]
#[serde(rename_all = "camelCase")]
pub struct PrivacyConfig {
    pub hide_cursor: bool,
    pub cursor_mode: String,
    pub block_mouse: bool,
    pub block_keyboard: bool,
    pub image: String,
    #[serde(default = "def_toggle")]
    pub hotkey_toggle: String,
    #[serde(default = "def_exit")]
    pub hotkey_exit: String,
    #[serde(default = "def_mouse")]
    pub hotkey_mouse: String,
    #[serde(default = "def_keyboard")]
    pub hotkey_keyboard: String,
    #[serde(default = "def_cursor")]
    pub hotkey_cursor: String,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MonitorInfo {
    pub name: String, pub x: i32, pub y: i32, pub width: u32, pub height: u32,
    pub scale_factor: f64, pub is_primary: bool,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DoctorStatus {
    pub exe_path: String, pub in_program_files: bool, pub signature_valid: bool,
    pub signature_message: String, pub windows_build_ok: bool,
}

fn app_dir() -> PathBuf {
    std::env::current_exe()
        .ok()
        .and_then(|p| p.parent().map(|d| d.to_path_buf()))
        .unwrap_or_else(|| PathBuf::from(r"C:\Program Files\PrivacyHelper"))
}

fn core_exe_path() -> PathBuf {
    let local = app_dir().join("PrivacyHelper.exe");
    if local.exists() { local } else { PathBuf::from(r"C:\Program Files\PrivacyHelper\PrivacyHelper.exe") }
}

fn exe_cfg_path() -> PathBuf {
    core_exe_path().parent().unwrap_or_else(|| std::path::Path::new(r"C:\Program Files\PrivacyHelper")).join("PrivacyHelper.cfg")
}

fn user_cfg_path() -> PathBuf {
    std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(app_dir).join("PrivacyHelper").join("PrivacyHelper.cfg")
}

#[cfg(target_os = "windows")]
fn shell_execute(verb: &str, file: &str, params: &str, dir: &str) -> Result<(), String> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr::null;

    extern "system" {
        fn ShellExecuteW(
            hwnd: *mut core::ffi::c_void, lpOperation: *const u16, lpFile: *const u16,
            lpParameters: *const u16, lpDirectory: *const u16, nShowCmd: i32,
        ) -> isize;
    }
    let to_w = |s: &str| -> Vec<u16> { OsStr::new(s).encode_wide().chain(std::iter::once(0)).collect() };
    let w_verb = to_w(verb);
    let w_file = to_w(file);
    let w_params = to_w(params);
    let w_dir = to_w(dir);
    let code = unsafe {
        ShellExecuteW(
            std::ptr::null_mut(), w_verb.as_ptr(), w_file.as_ptr(),
            if params.is_empty() { null() } else { w_params.as_ptr() },
            if dir.is_empty() { null() } else { w_dir.as_ptr() }, 1,
        )
    };
    if code <= 32 { Err(format!("ShellExecuteW 失败，返回码: {}", code)) } else { Ok(()) }
}

#[tauri::command(async)]
fn launch_core(mode: String) -> Result<(), String> {
    let exe = core_exe_path();
    if !exe.exists() { return Err(format!("未找到核心引擎: {}", exe.display())); }
    let args = match mode.as_str() {
        "test" => "-r test",
        "mousetest" => "-r mousetest",
        "keyboardtest" => "-r keyboardtest",
        "restorecursor" => "-r restorecursor",
        _ => "-r run",
    };
    let dir = exe.parent().map(|d| d.to_string_lossy().to_string()).unwrap_or_default();
    #[cfg(target_os = "windows")]
    { shell_execute("open", &exe.to_string_lossy(), args, &dir) }
    #[cfg(not(target_os = "windows"))]
    { let _ = (args, dir); Err("仅支持 Windows".into()) }
}

#[tauri::command(async)]
fn send_ipc(cmd: String) -> Result<serde_json::Value, String> {
    let mut pipe = OpenOptions::new().read(true).write(true).open(PIPE_PATH).map_err(|_| "OFFLINE".to_string())?;
    pipe.write_all(cmd.as_bytes()).map_err(|e| e.to_string())?;
    pipe.flush().map_err(|e| e.to_string())?;
    let mut buf = [0u8; 1024];
    let n = pipe.read(&mut buf).map_err(|e| e.to_string())?;
    let text = String::from_utf8_lossy(&buf[..n]);
    serde_json::from_str(&text).map_err(|e| format!("JSON 解析失败: {}", e))
}

#[tauri::command(async)]
fn read_config() -> PrivacyConfig {
    let path = if user_cfg_path().exists() { user_cfg_path() } else { exe_cfg_path() };
    let mut cfg = PrivacyConfig {
        hide_cursor: true, cursor_mode: "magnify".into(), block_mouse: true, block_keyboard: true, image: String::new(),
        hotkey_toggle: def_toggle(), hotkey_exit: def_exit(), hotkey_mouse: def_mouse(), hotkey_keyboard: def_keyboard(), hotkey_cursor: def_cursor(),
    };
    if let Ok(content) = fs::read_to_string(path) {
        let clean = content.trim_start_matches('\u{feff}');
        for line in clean.lines() {
            let trimmed = line.trim();
            if trimmed.is_empty() || trimmed.starts_with('#') || trimmed.starts_with(';') { continue; }
            if let Some((k, v)) = trimmed.split_once('=') {
                let key = k.trim().to_ascii_lowercase();
                let mut val = v.trim().to_string();
                if key != "image" {
                    if let Some(pos) = val.find(['#', ';']) { val = val[..pos].trim().to_string(); }
                } else { val = val.trim_matches('"').to_string(); }
                match key.as_str() {
                    "hidecursor" => cfg.hide_cursor = val == "1" || val.eq_ignore_ascii_case("true"),
                    "cursormode" => cfg.cursor_mode = if val.eq_ignore_ascii_case("replace") { "replace".into() } else { "magnify".into() },
                    "blockmouse" => cfg.block_mouse = val == "1" || val.eq_ignore_ascii_case("true"),
                    "blockkeyboard" => cfg.block_keyboard = val == "1" || val.eq_ignore_ascii_case("true"),
                    "image" => cfg.image = val,
                    "hotkey_toggle" if !val.is_empty() => cfg.hotkey_toggle = val,
                    "hotkey_exit" if !val.is_empty() => cfg.hotkey_exit = val,
                    "hotkey_mouse" if !val.is_empty() => cfg.hotkey_mouse = val,
                    "hotkey_keyboard" if !val.is_empty() => cfg.hotkey_keyboard = val,
                    "hotkey_cursor" if !val.is_empty() => cfg.hotkey_cursor = val,
                    _ => {}
                }
            }
        }
    }
    cfg
}

#[tauri::command(async)]
fn write_config(cfg: PrivacyConfig) -> Result<(), String> {
    let target = user_cfg_path();
    if let Some(parent) = target.parent() { fs::create_dir_all(parent).map_err(|e| e.to_string())?; }
    let mut lines = vec![
        "# PrivacyHelper.cfg (Managed by PrivacyHelper Panel)".to_string(),
        format!("hidecursor={}", if cfg.hide_cursor { 1 } else { 0 }),
        format!("cursormode={}", cfg.cursor_mode),
        format!("blockmouse={}", if cfg.block_mouse { 1 } else { 0 }),
        format!("blockkeyboard={}", if cfg.block_keyboard { 1 } else { 0 }),
        format!("hotkey_toggle={}", cfg.hotkey_toggle),
        format!("hotkey_exit={}", cfg.hotkey_exit),
        format!("hotkey_mouse={}", cfg.hotkey_mouse),
        format!("hotkey_keyboard={}", cfg.hotkey_keyboard),
        format!("hotkey_cursor={}", cfg.hotkey_cursor),
    ];
    if !cfg.image.trim().is_empty() { lines.push(format!("image={}", cfg.image.trim())); }
    else { lines.push("# image=".to_string()); }
    fs::write(target, lines.join("\r\n")).map_err(|e| e.to_string())
}

fn encode_base64(input: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity((input.len() + 2) / 3 * 4);
    for chunk in input.chunks(3) {
        let b0 = chunk[0] as usize;
        let b1 = if chunk.len() > 1 { chunk[1] as usize } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as usize } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[(n >> 18) & 63] as char);
        out.push(TABLE[(n >> 12) & 63] as char);
        out.push(if chunk.len() > 1 { TABLE[(n >> 6) & 63] as char } else { '=' });
        out.push(if chunk.len() > 2 { TABLE[n & 63] as char } else { '=' });
    }
    out
}

fn decode_base64(input: &str) -> Result<Vec<u8>, String> {
    let mut val = 0u32;
    let mut bits = -8i32;
    let mut out = Vec::with_capacity(input.len() * 3 / 4);
    for &b in input.as_bytes() {
        let d = match b {
            b'A'..=b'Z' => b - b'A',
            b'a'..=b'z' => b - b'a' + 26,
            b'0'..=b'9' => b - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            b'=' | b'\r' | b'\n' | b' ' => continue,
            _ => return Err("无效的 Base64".into()),
        };
        val = (val << 6) | (d as u32);
        bits += 6;
        if bits >= 0 { out.push(((val >> bits) & 0xFF) as u8); bits -= 8; }
    }
    Ok(out)
}

#[tauri::command(async)]
fn read_image_preview(path: String) -> Result<String, String> {
    let trimmed = path.trim();
    if trimmed.is_empty() { return Ok(String::new()); }
    let p = PathBuf::from(trimmed);
    let ext = p.extension().and_then(|e| e.to_str()).map(|e| e.to_ascii_lowercase()).unwrap_or_default();
    let mime = match ext.as_str() {
        "png" => "image/png", "jpg" | "jpeg" => "image/jpeg", "bmp" => "image/bmp",
        _ => return Err("仅支持 PNG / JPG / BMP 图片".into()),
    };
    let meta = fs::metadata(&p).map_err(|e| e.to_string())?;
    if meta.len() > 20 * 1024 * 1024 { return Err("图片超过 20MB，跳过预览".into()); }
    let bytes = fs::read(&p).map_err(|e| e.to_string())?;
    Ok(format!("data:{};base64,{}", mime, encode_base64(&bytes)))
}

#[tauri::command(async)]
fn save_preset_wallpaper(id: String, base64_png: String) -> Result<String, String> {
    if !id.chars().all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-') {
        return Err("非法预设名".into());
    }
    let dir = std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(app_dir).join("PrivacyHelper").join("presets");
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let target = dir.join(format!("{}.png", id));
    let clean = base64_png.split(',').last().unwrap_or(&base64_png);
    fs::write(&target, decode_base64(clean)?).map_err(|e| e.to_string())?;
    Ok(target.to_string_lossy().to_string())
}

#[tauri::command]
fn get_monitors(app: tauri::AppHandle) -> Vec<MonitorInfo> {
    let primary = app.primary_monitor().ok().flatten().and_then(|m| m.name().cloned());
    app.available_monitors().unwrap_or_default().into_iter().enumerate().map(|(idx, m)| {
        let pos = m.position(); let size = m.size();
        let name = m.name().cloned().unwrap_or_else(|| format!("Display {}", idx + 1));
        let is_primary = primary.as_deref() == Some(name.as_str()) || idx == 0;
        MonitorInfo { name, x: pos.x, y: pos.y, width: size.width, height: size.height, scale_factor: m.scale_factor(), is_primary }
    }).collect()
}

#[tauri::command(async)]
fn read_log_tail(max_lines: usize) -> Vec<String> {
    use std::io::Seek;
    let log_path = std::env::temp_dir().join("PrivacyHelper.log");
    let Ok(mut f) = fs::File::open(log_path) else { return vec![]; };
    let len = f.metadata().map(|m| m.len()).unwrap_or(0);
    if len > 16384 {
        let _ = f.seek(std::io::SeekFrom::End(-16384));
    }
    let mut bytes = Vec::new();
    if f.read_to_end(&mut bytes).is_err() { return vec![]; }
    let text = String::from_utf8_lossy(&bytes);
    let mut lines: Vec<String> = text.lines().map(|s| s.to_string()).collect();
    if len > 16384 && !lines.is_empty() { lines.remove(0); }
    if lines.len() > max_lines { lines = lines.split_off(lines.len() - max_lines); }
    lines
}

#[tauri::command(async)]
fn check_doctor() -> DoctorStatus {
    let exe = core_exe_path();
    let exe_str = exe.to_string_lossy().to_string();
    let pf_prefix = std::env::var("ProgramFiles").unwrap_or_else(|_| r"C:\Program Files".into()).to_ascii_lowercase();
    let in_program_files = exe_str.to_ascii_lowercase().starts_with(&pf_prefix);
    let mut sig_valid = false;
    let mut sig_msg = "未检查".to_string();
    let mut win_ok = false;

    #[cfg(target_os = "windows")]
    {
        const CREATE_NO_WINDOW: u32 = 0x08000000;
        let ps = format!(
            "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; $s=Get-AuthenticodeSignature '{}'; $b=[Environment]::OSVersion.Version.Build; \"$($s.Status)|$($s.StatusMessage)|$b\"",
            exe_str.replace('\'', "''")
        );
        if let Ok(out) = Command::new("powershell.exe").creation_flags(CREATE_NO_WINDOW).args(["-NoProfile", "-Command", &ps]).output() {
            let res = String::from_utf8_lossy(&out.stdout).trim().to_string();
            let parts: Vec<&str> = res.splitn(3, '|').collect();
            if parts.len() >= 2 {
                sig_valid = parts[0] == "Valid";
                sig_msg = format!("{} ({})", parts[0], parts[1]);
            }
            if parts.len() == 3 { win_ok = parts[2].trim().parse::<u32>().unwrap_or(0) >= 19041; }
        }
    }
    DoctorStatus { exe_path: exe_str, in_program_files, signature_valid: sig_valid, signature_message: sig_msg, windows_build_ok: win_ok }
}

#[tauri::command(async)]
fn run_elevated_installer() -> Result<(), String> {
    let candidates = [
        app_dir().join("install_privacyhelper.ps1"),
        PathBuf::from(r"C:\Program Files\PrivacyHelper\install_privacyhelper.ps1"),
    ];
    let script = candidates.into_iter().find(|p| p.exists())
        .ok_or_else(|| "未找到 install_privacyhelper.ps1，请从发布目录手动运行安装脚本".to_string())?;
    #[cfg(target_os = "windows")]
    {
        let args = format!("-NoProfile -ExecutionPolicy Bypass -File \"{}\" -Silent", script.display());
        let dir = script.parent().map(|d| d.to_string_lossy().to_string()).unwrap_or_default();
        shell_execute("runas", "powershell.exe", &args, &dir)
    }
    #[cfg(not(target_os = "windows"))]
    Err("仅支持 Windows".into())
}

#[tauri::command]
fn show_main_window(app: tauri::AppHandle) {
    if let Some(w) = app.get_webview_window("main") {
        let _ = w.unminimize();
        let _ = w.show();
        let _ = w.set_focus();
    }
    if let Some(tw) = app.get_webview_window("tray") {
        let _ = tw.hide();
    }
}

// ---------------- 全局启动/切换热键线程 (Windows RegisterHotKey) ----------------
static HOTKEY_TID: OnceLock<u32> = OnceLock::new();
static PANEL_HOTKEY_ERR: OnceLock<Mutex<String>> = OnceLock::new();

#[cfg(target_os = "windows")]
mod win_hk {
    use std::ffi::c_void;
    #[repr(C)] #[derive(Copy, Clone)] pub struct POINT { pub x: i32, pub y: i32 }
    #[repr(C)] #[derive(Copy, Clone)]
    pub struct MSG { pub hwnd: *mut c_void, pub message: u32, pub wparam: usize, pub lparam: isize, pub time: u32, pub pt: POINT }
    pub const WM_HOTKEY: u32 = 0x0312;
    pub const WM_APP_RELOAD: u32 = 0x800A;
    pub const MOD_ALT: u32 = 0x0001;
    pub const MOD_CONTROL: u32 = 0x0002;
    pub const MOD_SHIFT: u32 = 0x0004;
    pub const MOD_NOREPEAT: u32 = 0x4000;
    extern "system" {
        pub fn RegisterHotKey(hwnd: *mut c_void, id: i32, fsModifiers: u32, vk: u32) -> i32;
        pub fn UnregisterHotKey(hwnd: *mut c_void, id: i32) -> i32;
        pub fn GetMessageW(lpMsg: *mut MSG, hwnd: *mut c_void, min: u32, max: u32) -> i32;
        pub fn PeekMessageW(lpMsg: *mut MSG, hwnd: *mut c_void, min: u32, max: u32, remove: u32) -> i32;
        pub fn PostThreadMessageW(idThread: u32, msg: u32, wParam: usize, lParam: isize) -> i32;
        pub fn TranslateMessage(lpMsg: *const MSG) -> i32;
        pub fn DispatchMessageW(lpMsg: *const MSG) -> isize;
        pub fn GetCurrentThreadId() -> u32;
    }
}

#[cfg(target_os = "windows")]
fn parse_hotkey(spec: &str) -> Result<(u32, u32), String> {
    use win_hk::*;
    let mut mods = 0u32;
    let mut vk = 0u32;
    for raw in spec.split('+') {
        let tok = raw.trim().to_ascii_uppercase();
        match tok.as_str() {
            "CTRL" | "CONTROL" => mods |= MOD_CONTROL,
            "ALT" => mods |= MOD_ALT,
            "SHIFT" => mods |= MOD_SHIFT,
            "HOME" => vk = 0x24,
            "END" => vk = 0x23,
            "INSERT" => vk = 0x2D,
            "DELETE" => vk = 0x2E,
            "PAGEUP" => vk = 0x21,
            "PAGEDOWN" => vk = 0x22,
            "PAUSE" => vk = 0x13,
            "SPACE" => vk = 0x20,
            s if s.starts_with('F') && s.len() <= 3 => {
                if let Ok(n) = s[1..].parse::<u32>() {
                    if (1..=12).contains(&n) { vk = 0x70 + (n - 1); }
                }
            }
            s if s.len() == 1 => {
                let ch = s.as_bytes()[0];
                if ch.is_ascii_uppercase() || ch.is_ascii_digit() { vk = ch as u32; }
            }
            _ => {}
        }
    }
    if (mods & (MOD_CONTROL | MOD_ALT)) == 0 || vk == 0 {
        return Err(format!("无效热键格式: {}（需包含 Ctrl 或 Alt）", spec));
    }
    Ok((mods, vk))
}

#[cfg(target_os = "windows")]
fn apply_panel_hotkey() -> Result<(), String> {
    use std::ptr::null_mut;
    use win_hk::*;
    let cfg = read_config();
    unsafe { UnregisterHotKey(null_mut(), 1); }
    let (mods, vk) = parse_hotkey(&cfg.hotkey_toggle)?;
    let ok = unsafe { RegisterHotKey(null_mut(), 1, mods | MOD_NOREPEAT, vk) };
    let store = PANEL_HOTKEY_ERR.get_or_init(|| Mutex::new(String::new()));
    if ok == 0 {
        let msg = format!("全局热键 {} 注册失败（可能被其他软件占用）", cfg.hotkey_toggle);
        if let Ok(mut g) = store.lock() { *g = msg.clone(); }
        Err(msg)
    } else {
        if let Ok(mut g) = store.lock() { g.clear(); }
        Ok(())
    }
}

#[cfg(target_os = "windows")]
fn spawn_hotkey_thread() {
    use std::ptr::null_mut;
    use win_hk::*;
    let (ready_tx, ready_rx) = mpsc::channel::<u32>();
    std::thread::spawn(move || {
        let mut msg = MSG { hwnd: null_mut(), message: 0, wparam: 0, lparam: 0, time: 0, pt: POINT { x: 0, y: 0 } };
        unsafe { PeekMessageW(&mut msg, null_mut(), 0, 0, 0); }
        let _ = ready_tx.send(unsafe { GetCurrentThreadId() });
        let _ = apply_panel_hotkey();
        while unsafe { GetMessageW(&mut msg, null_mut(), 0, 0) } > 0 {
            if msg.message == WM_HOTKEY && msg.wparam == 1 {
                if send_ipc("STOP".into()).is_err() {
                    let _ = launch_core("run".into());
                }
            } else if msg.message == WM_APP_RELOAD {
                let res = apply_panel_hotkey();
                if msg.lparam != 0 {
                    let tx = unsafe { Box::from_raw(msg.lparam as *mut mpsc::Sender<Result<(), String>>) };
                    let _ = tx.send(res);
                }
            } else {
                unsafe { TranslateMessage(&msg); DispatchMessageW(&msg); }
            }
        }
    });
    if let Ok(tid) = ready_rx.recv() { let _ = HOTKEY_TID.set(tid); }
}

#[tauri::command]
fn reload_panel_hotkey() -> Result<(), String> {
    #[cfg(target_os = "windows")]
    {
        let Some(&tid) = HOTKEY_TID.get() else { return Err("热键线程未启动".into()); };
        let (tx, rx) = mpsc::channel::<Result<(), String>>();
        let ptr = Box::into_raw(Box::new(tx)) as isize;
        unsafe { win_hk::PostThreadMessageW(tid, win_hk::WM_APP_RELOAD, 0, ptr); }
        rx.recv_timeout(std::time::Duration::from_secs(2)).unwrap_or_else(|_| Err("热键重载超时".into()))
    }
    #[cfg(not(target_os = "windows"))]
    Ok(())
}

#[tauri::command]
fn get_panel_hotkey_error() -> String {
    PANEL_HOTKEY_ERR.get().and_then(|m| m.lock().ok()).map(|g| g.clone()).unwrap_or_default()
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_single_instance::init(|app, _args, _cwd| {
            show_main_window(app.clone());
        }))
        .plugin(tauri_plugin_dialog::init())
        .invoke_handler(tauri::generate_handler![
            launch_core, send_ipc, read_config, write_config, read_image_preview,
            save_preset_wallpaper, get_monitors, read_log_tail, check_doctor,
            run_elevated_installer, show_main_window, reload_panel_hotkey, get_panel_hotkey_error
        ])
        .setup(|app| {
            #[cfg(target_os = "windows")]
            spawn_hotkey_thread();

            let show_item = MenuItemBuilder::with_id("show", "打开主控制台").build(app)?;
            let quit_item = MenuItemBuilder::with_id("quit", "退出控制面板").build(app)?;
            let menu = MenuBuilder::new(app).items(&[&show_item, &quit_item]).build()?;

            TrayIconBuilder::new()
                .icon(app.default_window_icon().unwrap().clone())
                .tooltip("PrivacyHelper")
                .menu(&menu)
                .show_menu_on_left_click(false)
                .on_menu_event(|app, event| match event.id().as_ref() {
                    "show" => show_main_window(app.clone()),
                    "quit" => app.exit(0),
                    _ => {}
                })
                .on_tray_icon_event(|tray, event| {
                    if let TrayIconEvent::Click { button: MouseButton::Left, button_state: MouseButtonState::Up, rect, .. } = event {
                        let app = tray.app_handle();
                        if let Some(tray_win) = app.get_webview_window("tray") {
                            if tray_win.is_visible().unwrap_or(false) { let _ = tray_win.hide(); }
                            else {
                                if let tauri::Position::Physical(pos) = rect.position {
                                    let _ = tray_win.set_position(PhysicalPosition::new((pos.x - 290).max(16), (pos.y - 420).max(16)));
                                }
                                let _ = tray_win.show();
                                let _ = tray_win.set_focus();
                            }
                        }
                    }
                })
                .build(app)?;

            if let Some(main_win) = app.get_webview_window("main") {
                let _ = main_win.set_theme(Some(tauri::Theme::Dark));
                let w_clone = main_win.clone();
                main_win.on_window_event(move |event| {
                    if let WindowEvent::CloseRequested { api, .. } = event {
                        api.prevent_close();
                        let _ = w_clone.hide();
                    }
                });
            }
            if let Some(tray_win) = app.get_webview_window("tray") {
                let tw_clone = tray_win.clone();
                tray_win.on_window_event(move |event| {
                    if let WindowEvent::Focused(false) = event { let _ = tw_clone.hide(); }
                });
            }
            Ok(())
        })
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}