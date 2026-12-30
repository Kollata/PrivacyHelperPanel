use serde::{Deserialize, Serialize};
use std::fs::{self, OpenOptions};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::{mpsc, Mutex, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};
use tauri::{
    menu::{MenuBuilder, MenuItemBuilder},
    tray::{MouseButton, MouseButtonState, TrayIconBuilder, TrayIconEvent},
    Manager, PhysicalPosition, WindowEvent,
};

const PIPE_PATH: &str = r"\\.\pipe\PrivacyHelperIPC";
const ELEVATOR_PIPE_PATH: &str = r"\\.\pipe\PrivacyHelperElevator";
static FORCE_ELEVATOR: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static LAUNCH_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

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
    pub elevator_installed: bool, pub elevator_running: bool,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DesktopWallpaperPayload {
    pub changed: bool,
    pub kind: String,
    pub data_url: String,
    pub color: String,
    pub signature: String,
}

struct ConfigCache {
    path: PathBuf,
    modified: Option<SystemTime>,
    len: u64,
    cfg: PrivacyConfig,
}
static CFG_CACHE: OnceLock<Mutex<Option<ConfigCache>>> = OnceLock::new();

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
    core_exe_path().parent().unwrap_or_else(|| Path::new(r"C:\Program Files\PrivacyHelper")).join("PrivacyHelper.cfg")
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

#[cfg(target_os = "windows")]
fn check_elevator_service() -> (bool, bool) {
    use core::ffi::c_void;
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr::null;

    #[repr(C)]
    struct ServiceStatus {
        dw_service_type: u32,
        dw_current_state: u32,
        dw_controls_accepted: u32,
        dw_win32_exit_code: u32,
        dw_service_specific_exit_code: u32,
        dw_check_point: u32,
        dw_wait_hint: u32,
    }

    #[link(name = "advapi32")]
    extern "system" {
        fn OpenSCManagerW(lp_machine_name: *const u16, lp_database_name: *const u16, dw_desired_access: u32) -> *mut c_void;
        fn OpenServiceW(h_sc_manager: *mut c_void, lp_service_name: *const u16, dw_desired_access: u32) -> *mut c_void;
        fn QueryServiceStatus(h_service: *mut c_void, lp_service_status: *mut ServiceStatus) -> i32;
        fn CloseServiceHandle(h_sc_object: *mut c_void) -> i32;
    }

    let scm = unsafe { OpenSCManagerW(null(), null(), 0x0001) };
    if scm.is_null() { return (false, false); }
    let name: Vec<u16> = OsStr::new("PrivacyHelperElevator").encode_wide().chain(std::iter::once(0)).collect();
    let svc = unsafe { OpenServiceW(scm, name.as_ptr(), 0x0004) };
    if svc.is_null() {
        unsafe { CloseServiceHandle(scm); }
        return (false, false);
    }
    let mut status = ServiceStatus {
        dw_service_type: 0, dw_current_state: 0, dw_controls_accepted: 0,
        dw_win32_exit_code: 0, dw_service_specific_exit_code: 0, dw_check_point: 0, dw_wait_hint: 0,
    };
    let ok = unsafe { QueryServiceStatus(svc, &mut status) };
    unsafe {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
    }
    (true, ok != 0 && status.dw_current_state == 4)
}

#[cfg(target_os = "windows")]
fn request_elevated_relaunch_internal(mode: &str) -> Result<String, String> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;

    let allowed = ["run", "test", "mousetest", "keyboardtest", "restorecursor"];
    if !allowed.contains(&mode) {
        return Err(format!("不支持的模式: {}", mode));
    }

    #[link(name = "kernel32")]
    extern "system" {
        fn WaitNamedPipeW(lp_named_pipe_name: *const u16, n_time_out: u32) -> i32;
    }

    use std::os::windows::fs::OpenOptionsExt;
    let mut pipe_opt = None;
    for attempt in 0..5 {
        match OpenOptions::new().access_mode(0x0012_019B).security_qos_flags(0x0011_0000).open(ELEVATOR_PIPE_PATH) {
            Ok(p) => { pipe_opt = Some(p); break; }
            Err(e) if e.raw_os_error() == Some(231) && attempt < 4 => {
                let w_pipe: Vec<u16> = OsStr::new(ELEVATOR_PIPE_PATH).encode_wide().chain(std::iter::once(0)).collect();
                if unsafe { WaitNamedPipeW(w_pipe.as_ptr(), 300) } == 0 {
                    std::thread::sleep(std::time::Duration::from_millis(30));
                }
            }
            Err(e) => return Err(format!("无法连接 Elevator 服务（可能未安装或未启动）: {}", e)),
        }
    }
    let mut pipe = pipe_opt.ok_or_else(|| "Elevator 管道繁忙".to_string())?;

    let wide: Vec<u16> = OsStr::new(mode).encode_wide().collect();
    let bytes: &[u8] = unsafe { std::slice::from_raw_parts(wide.as_ptr() as *const u8, wide.len() * 2) };
    pipe.write_all(bytes).map_err(|e| e.to_string())?;

    let mut buf = [0u8; 512];
    let n = pipe.read(&mut buf).map_err(|e| e.to_string())?;
    let wide_reply: Vec<u16> = buf[..n].chunks_exact(2).map(|c| u16::from_ne_bytes([c[0], c[1]])).collect();
    Ok(String::from_utf16_lossy(&wide_reply))
}

#[cfg(target_os = "windows")]
fn is_core_mutex_alive() -> bool {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn OpenMutexW(dw_desired_access: u32, b_inherit_handle: i32, lp_name: *const u16) -> *mut core::ffi::c_void;
        fn CloseHandle(h_object: *mut core::ffi::c_void) -> i32;
    }
    let name: Vec<u16> = OsStr::new(r"Local\PrivacyHelperSingleInstance")
        .encode_wide().chain(std::iter::once(0)).collect();
    let h = unsafe { OpenMutexW(0x0010_0000, 0, name.as_ptr()) };
    if !h.is_null() {
        unsafe { CloseHandle(h); }
        return true;
    }
    std::io::Error::last_os_error().raw_os_error() == Some(5)
}

#[cfg(target_os = "windows")]
fn wait_for_core_exit() {
    for _ in 0..40 {
        if !is_core_mutex_alive() && send_ipc("STATUS".into()).is_err() {
            std::thread::sleep(std::time::Duration::from_millis(50));
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

#[cfg(target_os = "windows")]
fn wait_for_core_ready() -> Option<serde_json::Value> {
    for _ in 0..40 {
        std::thread::sleep(std::time::Duration::from_millis(60));
        if let Ok(v) = send_ipc("STATUS".into()) {
            let band = v["windowBand"].as_u64().unwrap_or(0);
            let band_known = v["windowBandKnown"].as_bool().unwrap_or(true);
            if band > 0 || !band_known {
                return Some(v);
            }
        }
    }
    None
}

#[tauri::command(async)]
fn request_elevated_relaunch(mode: String) -> Result<String, String> {
    #[cfg(target_os = "windows")]
    { request_elevated_relaunch_internal(&mode) }
    #[cfg(not(target_os = "windows"))]
    { let _ = mode; Err("仅支持 Windows".into()) }
}

#[tauri::command(async)]
fn launch_core(mode: String) -> Result<(), String> {
    use std::sync::atomic::Ordering;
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
    {
        let is_overlay = matches!(mode.as_str(), "run" | "test" | "");
        if !is_overlay {
            return shell_execute("open", &exe.to_string_lossy(), args, &dir);
        }

        let _guard = LAUNCH_LOCK.get_or_init(|| Mutex::new(())).lock().map_err(|e| e.to_string())?;
        let elev_mode = if mode == "test" { "test" } else { "run" };

        if send_ipc("STATUS".into()).is_ok() {
            return Ok(());
        }
        if is_core_mutex_alive() {
            wait_for_core_exit();
        }

        if FORCE_ELEVATOR.load(Ordering::Relaxed) {
            if let Ok(reply) = request_elevated_relaunch_internal(elev_mode) {
                if reply.starts_with("OK:") {
                    let _ = wait_for_core_ready();
                    return Ok(());
                }
            }
            FORCE_ELEVATOR.store(false, Ordering::Relaxed);
        }

        shell_execute("open", &exe.to_string_lossy(), args, &dir)?;

        if let Some(v) = wait_for_core_ready() {
            let ui_ok = v["uiAccess"].as_bool().unwrap_or(false);
            let band = v["windowBand"].as_u64().unwrap_or(0);
            let band_known = v["windowBandKnown"].as_bool().unwrap_or(true);
            if !ui_ok || (band_known && band != 2) {
                let (_, elev_running) = check_elevator_service();
                if elev_running {
                    let _ = send_ipc("STOP".into());
                    wait_for_core_exit();
                    match request_elevated_relaunch_internal(elev_mode) {
                        Ok(reply) if reply.starts_with("OK:") => {
                            if let Some(v2) = wait_for_core_ready() {
                                let ui2 = v2["uiAccess"].as_bool().unwrap_or(false);
                                let b2 = v2["windowBand"].as_u64().unwrap_or(0);
                                let bk2 = v2["windowBandKnown"].as_bool().unwrap_or(true);
                                if ui2 && (!bk2 || b2 == 2) {
                                    FORCE_ELEVATOR.store(true, Ordering::Relaxed);
                                }
                            }
                            return Ok(());
                        }
                        _ => {
                            let _ = shell_execute("open", &exe.to_string_lossy(), args, &dir);
                        }
                    }
                }
            }
        }
        Ok(())
    }
    #[cfg(not(target_os = "windows"))]
    { let _ = (args, dir); Err("仅支持 Windows".into()) }
}

#[tauri::command(async)]
fn send_ipc(cmd: String) -> Result<serde_json::Value, String> {
    #[cfg(target_os = "windows")]
    #[link(name = "kernel32")]
    extern "system" {
        fn WaitNamedPipeW(lp_named_pipe_name: *const u16, n_time_out: u32) -> i32;
    }

    let mut pipe_opt = None;
    for attempt in 0..5 {
        #[cfg(target_os = "windows")]
        let open_res = {
            use std::os::windows::fs::OpenOptionsExt;
            OpenOptions::new().access_mode(0x0012_019B).security_qos_flags(0x0011_0000).open(PIPE_PATH)
        };
        #[cfg(not(target_os = "windows"))]
        let open_res = OpenOptions::new().read(true).write(true).open(PIPE_PATH);
        match open_res {
            Ok(p) => {
                pipe_opt = Some(p);
                break;
            }
            Err(e) if e.raw_os_error() == Some(231) && attempt < 4 => {
                #[cfg(target_os = "windows")]
                {
                    use std::ffi::OsStr;
                    use std::os::windows::ffi::OsStrExt;
                    let w_pipe: Vec<u16> = OsStr::new(PIPE_PATH).encode_wide().chain(std::iter::once(0)).collect();
                    if unsafe { WaitNamedPipeW(w_pipe.as_ptr(), 200) } == 0 {
                        std::thread::sleep(std::time::Duration::from_millis(25));
                    }
                }
                #[cfg(not(target_os = "windows"))]
                std::thread::sleep(std::time::Duration::from_millis(40));
            }
            Err(_) => return Err("OFFLINE".to_string()),
        }
    }
    let mut pipe = pipe_opt.ok_or_else(|| "OFFLINE".to_string())?;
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
    let meta = fs::metadata(&path).ok();
    let modified = meta.as_ref().and_then(|m| m.modified().ok());
    let len = meta.as_ref().map(|m| m.len()).unwrap_or(0);

    let cache_lock = CFG_CACHE.get_or_init(|| Mutex::new(None));
    if let Ok(guard) = cache_lock.lock() {
        if let Some(cached) = guard.as_ref() {
            if cached.path == path && cached.modified.is_some() && cached.modified == modified && cached.len == len {
                return cached.cfg.clone();
            }
        }
    }

    let mut cfg = PrivacyConfig {
        hide_cursor: true, cursor_mode: "magnify".into(), block_mouse: true, block_keyboard: true, image: String::new(),
        hotkey_toggle: def_toggle(), hotkey_exit: def_exit(), hotkey_mouse: def_mouse(), hotkey_keyboard: def_keyboard(), hotkey_cursor: def_cursor(),
    };
    if let Ok(content) = fs::read_to_string(&path) {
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

    if let Ok(mut guard) = cache_lock.lock() {
        *guard = Some(ConfigCache { path, modified, len, cfg: cfg.clone() });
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
    let tmp = target.with_extension("cfg.tmp");
    fs::write(&tmp, lines.join("\r\n")).map_err(|e| e.to_string())?;
    fs::rename(&tmp, &target).map_err(|e| e.to_string())?;

    let meta = fs::metadata(&target).ok();
    let cache_lock = CFG_CACHE.get_or_init(|| Mutex::new(None));
    if let Ok(mut guard) = cache_lock.lock() {
        *guard = Some(ConfigCache {
            path: target,
            modified: meta.as_ref().and_then(|m| m.modified().ok()),
            len: meta.as_ref().map(|m| m.len()).unwrap_or(0),
            cfg,
        });
    }
    Ok(())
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

fn detect_image_mime(bytes: &[u8], path: &Path) -> Option<&'static str> {
    if bytes.starts_with(&[0x89, b'P', b'N', b'G']) { return Some("image/png"); }
    if bytes.starts_with(&[0xFF, 0xD8, 0xFF]) { return Some("image/jpeg"); }
    if bytes.starts_with(b"BM") { return Some("image/bmp"); }
    if bytes.len() >= 12 && &bytes[0..4] == b"RIFF" && &bytes[8..12] == b"WEBP" { return Some("image/webp"); }
    let ext = path.extension().and_then(|e| e.to_str()).map(|e| e.to_ascii_lowercase()).unwrap_or_default();
    match ext.as_str() {
        "png" => Some("image/png"),
        "jpg" | "jpeg" => Some("image/jpeg"),
        "bmp" => Some("image/bmp"),
        "webp" => Some("image/webp"),
        _ => None,
    }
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

#[tauri::command(async)]
fn check_files_exist(paths: Vec<String>) -> Vec<String> {
    paths.into_iter().filter(|p| !p.trim().is_empty() && Path::new(p).is_file()).collect()
}

#[tauri::command(async)]
fn get_desktop_wallpaper(cached_sig: Option<String>) -> DesktopWallpaperPayload {
    #[cfg(target_os = "windows")]
    {
        use core::ffi::c_void;
        #[link(name = "user32")]
        extern "system" {
            fn SystemParametersInfoW(ui_action: u32, ui_param: u32, pv_param: *mut c_void, f_win_ini: u32) -> i32;
            fn GetSysColor(n_index: i32) -> u32;
        }
        const SPI_GETDESKWALLPAPER: u32 = 0x0073;
        const COLOR_DESKTOP: i32 = 1;

        let mut buf = [0u16; 512];
        let ok = unsafe { SystemParametersInfoW(SPI_GETDESKWALLPAPER, buf.len() as u32, buf.as_mut_ptr() as *mut c_void, 0) };
        let wall_path = if ok != 0 {
            let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            String::from_utf16_lossy(&buf[..end]).trim().to_string()
        } else {
            String::new()
        };

        if !wall_path.is_empty() {
            let p = Path::new(&wall_path);
            if let Ok(meta) = fs::metadata(p) {
                if meta.is_file() && meta.len() <= 25 * 1024 * 1024 {
                    let mtime = meta.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map(|d| d.as_secs()).unwrap_or(0);
                    let sig = format!("img:{}|{}|{}", wall_path, mtime, meta.len());
                    if cached_sig.as_deref() == Some(sig.as_str()) {
                        return DesktopWallpaperPayload { changed: false, kind: "image".into(), data_url: String::new(), color: String::new(), signature: sig };
                    }
                    if let Ok(bytes) = fs::read(p) {
                        if let Some(mime) = detect_image_mime(&bytes, p) {
                            return DesktopWallpaperPayload {
                                changed: true,
                                kind: "image".into(),
                                data_url: format!("data:{};base64,{}", mime, encode_base64(&bytes)),
                                color: String::new(),
                                signature: sig,
                            };
                        }
                    }
                }
            }
        }

        let cref = unsafe { GetSysColor(COLOR_DESKTOP) };
        let hex = format!("#{:02X}{:02X}{:02X}", cref & 0xFF, (cref >> 8) & 0xFF, (cref >> 16) & 0xFF);
        let sig = format!("color:{}", hex);
        if cached_sig.as_deref() == Some(sig.as_str()) {
            return DesktopWallpaperPayload { changed: false, kind: "color".into(), data_url: String::new(), color: hex, signature: sig };
        }
        DesktopWallpaperPayload { changed: true, kind: "color".into(), data_url: String::new(), color: hex, signature: sig }
    }
    #[cfg(not(target_os = "windows"))]
    {
        let _ = cached_sig;
        DesktopWallpaperPayload { changed: false, kind: "none".into(), data_url: String::new(), color: String::new(), signature: String::new() }
    }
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

#[cfg(target_os = "windows")]
fn verify_authenticode_native(path: &str) -> (bool, String) {
    use core::ffi::c_void;
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr::null_mut;

    #[repr(C)]
    struct Guid { data1: u32, data2: u16, data3: u16, data4: [u8; 8] }

    #[repr(C)]
    struct WinTrustFileInfo {
        cb_struct: u32,
        pcwsz_file_path: *const u16,
        h_file: *mut c_void,
        pg_known_subject: *mut Guid,
    }

    #[repr(C)]
    struct WinTrustData {
        cb_struct: u32,
        p_policy_callback_data: *mut c_void,
        p_sip_client_data: *mut c_void,
        dw_ui_choice: u32,
        fdw_revocation_checks: u32,
        dw_union_choice: u32,
        p_file: *mut WinTrustFileInfo,
        dw_state_action: u32,
        h_wvt_state_data: *mut c_void,
        pwsz_url_reference: *const u16,
        dw_prov_flags: u32,
        dw_ui_context: u32,
        p_signature_settings: *mut c_void,
    }

    #[link(name = "wintrust")]
    extern "system" {
        fn WinVerifyTrust(hwnd: *mut c_void, pg_action_id: *const Guid, p_wvt_data: *mut c_void) -> i32;
    }

    const INVALID_HANDLE_VALUE: *mut c_void = (-1isize) as *mut c_void;
    const WTD_UI_NONE: u32 = 2;
    const WTD_REVOKE_NONE: u32 = 0;
    const WTD_CHOICE_FILE: u32 = 1;
    const WTD_STATEACTION_VERIFY: u32 = 1;
    const WTD_STATEACTION_CLOSE: u32 = 2;
    const WTD_REVOCATION_CHECK_NONE: u32 = 0x0000_0010;
    const ACTION_VERIFY_V2: Guid = Guid {
        data1: 0x00AA_C56B,
        data2: 0xCD44,
        data3: 0x11d0,
        data4: [0x8C, 0xC2, 0x00, 0xC0, 0x4F, 0xC2, 0x95, 0xEE],
    };

    let wide: Vec<u16> = OsStr::new(path).encode_wide().chain(std::iter::once(0)).collect();
    let mut file_info = WinTrustFileInfo {
        cb_struct: std::mem::size_of::<WinTrustFileInfo>() as u32,
        pcwsz_file_path: wide.as_ptr(),
        h_file: null_mut(),
        pg_known_subject: null_mut(),
    };
    let mut wvt = WinTrustData {
        cb_struct: std::mem::size_of::<WinTrustData>() as u32,
        p_policy_callback_data: null_mut(),
        p_sip_client_data: null_mut(),
        dw_ui_choice: WTD_UI_NONE,
        fdw_revocation_checks: WTD_REVOKE_NONE,
        dw_union_choice: WTD_CHOICE_FILE,
        p_file: &mut file_info,
        dw_state_action: WTD_STATEACTION_VERIFY,
        h_wvt_state_data: null_mut(),
        pwsz_url_reference: null_mut(),
        dw_prov_flags: WTD_REVOCATION_CHECK_NONE,
        dw_ui_context: 0,
        p_signature_settings: null_mut(),
    };

    let status = unsafe { WinVerifyTrust(INVALID_HANDLE_VALUE, &ACTION_VERIFY_V2, &mut wvt as *mut _ as *mut c_void) };
    wvt.dw_state_action = WTD_STATEACTION_CLOSE;
    unsafe { WinVerifyTrust(INVALID_HANDLE_VALUE, &ACTION_VERIFY_V2, &mut wvt as *mut _ as *mut c_void); }

    match status as u32 {
        0 => (true, "Valid (签名受信任)".into()),
        0x800B_0100 => (false, "NotSigned (文件未签名)".into()),
        0x800B_0109 => (false, "UntrustedRoot (根证书未受信任)".into()),
        0x800B_0101 => (false, "Expired (签名证书已过期)".into()),
        0x8009_6010 => (false, "HashMismatch (文件校验不匹配)".into()),
        code => (false, format!("Invalid (WinVerifyTrust: 0x{:08X})", code)),
    }
}

#[cfg(target_os = "windows")]
fn get_windows_build_native() -> u32 {
    #[repr(C)]
    struct OsVersionInfoW {
        dw_os_version_info_size: u32,
        dw_major_version: u32,
        dw_minor_version: u32,
        dw_build_number: u32,
        dw_platform_id: u32,
        sz_csd_version: [u16; 128],
    }
    #[link(name = "ntdll")]
    extern "system" {
        fn RtlGetVersion(lp_version_information: *mut OsVersionInfoW) -> i32;
    }
    let mut info = OsVersionInfoW {
        dw_os_version_info_size: std::mem::size_of::<OsVersionInfoW>() as u32,
        dw_major_version: 0,
        dw_minor_version: 0,
        dw_build_number: 0,
        dw_platform_id: 0,
        sz_csd_version: [0; 128],
    };
    if unsafe { RtlGetVersion(&mut info) } == 0 { info.dw_build_number } else { 0 }
}

#[tauri::command(async)]
fn check_doctor() -> DoctorStatus {
    let exe = core_exe_path();
    let exe_str = exe.to_string_lossy().to_string();
    let pf_prefix = std::env::var("ProgramFiles").unwrap_or_else(|_| r"C:\Program Files".into()).to_ascii_lowercase();
    let in_program_files = exe_str.to_ascii_lowercase().starts_with(&pf_prefix);

    #[cfg(target_os = "windows")]
    let (sig_valid, sig_msg, win_ok, elev_inst, elev_run) = {
        let (sv, sm) = if exe.exists() { verify_authenticode_native(&exe_str) } else { (false, "文件不存在".into()) };
        let (ei, er) = check_elevator_service();
        (sv, sm, get_windows_build_native() >= 19041, ei, er)
    };
    #[cfg(not(target_os = "windows"))]
    let (sig_valid, sig_msg, win_ok, elev_inst, elev_run) = (false, "仅支持 Windows".to_string(), false, false, false);

    DoctorStatus {
        exe_path: exe_str, in_program_files, signature_valid: sig_valid, signature_message: sig_msg,
        windows_build_ok: win_ok, elevator_installed: elev_inst, elevator_running: elev_run,
    }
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
                std::thread::spawn(|| {
                    if send_ipc("STOP".into()).is_err() {
                        let _ = launch_core("run".into());
                    }
                });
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
            launch_core, request_elevated_relaunch, send_ipc, read_config, write_config, read_image_preview,
            save_preset_wallpaper, check_files_exist, get_desktop_wallpaper,
            get_monitors, read_log_tail, check_doctor,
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
                            if tray_win.is_visible().unwrap_or(false) {
                                let _ = tray_win.hide();
                            } else {
                                let (raw_x, raw_y) = match rect.position {
                                    tauri::Position::Physical(p) => (p.x, p.y),
                                    tauri::Position::Logical(p) => (p.x as i32, p.y as i32),
                                };
                                let (raw_w, raw_h) = match rect.size {
                                    tauri::Size::Physical(s) => (s.width as i32, s.height as i32),
                                    tauri::Size::Logical(s) => (s.width as i32, s.height as i32),
                                };
                                let icon_cx = raw_x + raw_w / 2;
                                let icon_cy = raw_y + raw_h / 2;
                                let target_mon = app.available_monitors().unwrap_or_default().into_iter().find(|m| {
                                    let mp = m.position();
                                    let ms = m.size();
                                    icon_cx >= mp.x && icon_cx < mp.x + ms.width as i32 && icon_cy >= mp.y && icon_cy < mp.y + ms.height as i32
                                }).or_else(|| app.primary_monitor().ok().flatten());

                                let (mx, my, mw, mh, scale) = if let Some(m) = target_mon {
                                    let mp = m.position();
                                    let ms = m.size();
                                    (mp.x, mp.y, ms.width as i32, ms.height as i32, m.scale_factor())
                                } else {
                                    (0, 0, 1920, 1080, 1.0)
                                };
                                let win_w = (324.0 * scale).round() as i32;
                                let win_h = (410.0 * scale).round() as i32;
                                let gap = (10.0 * scale).round() as i32;

                                let min_x = mx + gap;
                                let max_x = (mx + mw - win_w - gap).max(min_x);
                                let min_y = my + gap;
                                let max_y = (my + mh - win_h - gap).max(min_y);
                                let x = (icon_cx - win_w / 2).clamp(min_x, max_x);
                                let y = if icon_cy > my + mh / 2 { raw_y - win_h - gap } else { raw_y + raw_h + gap }.clamp(min_y, max_y);

                                let _ = tray_win.set_position(PhysicalPosition::new(x, y));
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
