// PrivacyHelper.cpp
// Version: v0.4.2 (Sidecar IPC + WTS session recovery + stuck-key fix + low-power timer)
//
// Build (the uiAccess manifest MUST be given on the linker command line):
//   cl /utf-8 /EHsc /O2 /std:c++17 /DUNICODE /D_UNICODE PrivacyHelper_en.cpp /Fe:PrivacyHelper.exe
//      /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED "/MANIFESTUAC:level='asInvoker' uiAccess='true'"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define OEMRESOURCE
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <magnification.h>
#include <wtsapi32.h>
#include <string>
#include <vector>
#include <fstream>
#include <cstdio>
#include <climits>
#include <atomic>
#include <mutex>
#include <sddl.h>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "magnification.lib")
#pragma comment(lib, "wtsapi32.lib")

// ---------------------------------------------------------------------
// Logging: Writes to %TEMP%\PrivacyHelper.log.
// ---------------------------------------------------------------------
static std::mutex g_logMutex;

static void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, args);
    va_end(args);

    wchar_t path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    wcscat_s(path, L"PrivacyHelper.log");

    std::lock_guard<std::mutex> lock(g_logMutex);
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 1024 * 1024))
    {
        std::wstring oldPath = std::wstring(path) + L".old";
        MoveFileExW(path, oldPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a, ccs=UTF-8") == 0 && f)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fwprintf(f, L"[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buf);
        fclose(f);
    }
}

static bool HasUIAccess()
{
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken))
        return false;

    DWORD uiAccess = 0, len = 0;
    bool ok = GetTokenInformation(hToken, TokenUIAccess, &uiAccess, sizeof(uiAccess), &len)
        && uiAccess != 0;

    CloseHandle(hToken);
    return ok;
}

// ---------------------------------------------------------------------
// Overlay window & state
// ---------------------------------------------------------------------

static HWND g_hwnd = nullptr;
static HWINEVENTHOOK g_hookForeground = nullptr;
static std::atomic<ULONGLONG> g_lastHeartbeat{ 0 };
static bool g_testMode = false;
static bool g_wtsRegistered = false;

// ---- Mouse & keyboard input blocking ----
static HHOOK g_mouseHook = nullptr;
static std::atomic<bool> g_blockLocalMouse{ true };
static std::atomic<bool> g_mouseTestLogging{ false };

static HHOOK g_keyboardHook = nullptr;
static std::atomic<bool> g_blockLocalKeyboard{ true };
static std::atomic<bool> g_keyboardTestLogging{ false };
static bool g_blockedKeyDown[256]{};

// ---- Background image & scaled cache ----
static std::wstring g_configImagePath;
static Gdiplus::Bitmap* g_bgImage = nullptr;
static HBITMAP g_cachedBgBmp = nullptr;
static int g_cachedBgW = 0;
static int g_cachedBgH = 0;
static ULONG_PTR g_gdiplusToken = 0;

// ---- Cursor hiding ----
static std::atomic<bool> g_hideCursorEnabled{ true };
static std::atomic<bool> g_useMagnifier{ true };
static std::atomic<DWORD> g_windowBand{ 0 };
static std::atomic<bool> g_windowBandKnown{ false };
static std::atomic<ULONGLONG> g_testStartTick{ 0 };
static std::atomic<bool> g_ipcRunning{ false };
static constexpr wchar_t IPC_PIPE_NAME[] = L"\\\\.\\pipe\\PrivacyHelperIPC";
static std::atomic<int> g_cursorApplied{ 0 }; // 0=none, 1=replaced, 2=magnifier

constexpr UINT HOTKEY_ID = 1;
constexpr UINT HOTKEY_ID_TOGGLE_MOUSE = 2;
constexpr UINT HOTKEY_ID_TOGGLE_KEYBOARD = 3;
constexpr UINT HOTKEY_ID_TOGGLE_CURSOR = 4;
constexpr UINT TIMER_HEARTBEAT = 1001;
constexpr UINT TIMER_MONITOR = 1002;
constexpr UINT TIMER_AUTOCLOSE = 1003;
constexpr UINT WM_RESTORE_TOPMOST = WM_APP + 1;
constexpr UINT WM_IPC_SET_STATE = WM_APP + 2;

struct HotkeySpec {
    UINT mods = MOD_CONTROL | MOD_ALT;
    UINT vk = 0;
    bool operator==(const HotkeySpec& o) const { return mods == o.mods && vk == o.vk; }
    bool operator!=(const HotkeySpec& o) const { return !(*this == o); }
};

static HotkeySpec g_hkToggle{ MOD_CONTROL | MOD_ALT, VK_F9 };
static HotkeySpec g_hkExit{ MOD_CONTROL | MOD_ALT, VK_F12 };
static HotkeySpec g_hkMouse{ MOD_CONTROL | MOD_ALT, VK_F11 };
static HotkeySpec g_hkKeyboard{ MOD_CONTROL | MOD_ALT, VK_F10 };
static HotkeySpec g_hkCursor{ MOD_CONTROL | MOD_ALT, VK_F8 };

static bool ParseHotkeyWide(const std::wstring& s, HotkeySpec& out)
{
    UINT mods = 0, vk = 0;
    size_t start = 0;
    while (start < s.size()) {
        size_t plus = s.find(L'+', start);
        std::wstring tok = (plus == std::wstring::npos) ? s.substr(start) : s.substr(start, plus - start);
        size_t a = tok.find_first_not_of(L" \t"), b = tok.find_last_not_of(L" \t");
        if (a != std::wstring::npos) {
            tok = tok.substr(a, b - a + 1);
            if (_wcsicmp(tok.c_str(), L"ctrl") == 0 || _wcsicmp(tok.c_str(), L"control") == 0) mods |= MOD_CONTROL;
            else if (_wcsicmp(tok.c_str(), L"alt") == 0) mods |= MOD_ALT;
            else if (_wcsicmp(tok.c_str(), L"shift") == 0) mods |= MOD_SHIFT;
            else if ((tok[0] == L'f' || tok[0] == L'F') && tok.size() >= 2 && tok.size() <= 3) {
                int fn = _wtoi(tok.c_str() + 1);
                if (fn >= 1 && fn <= 12) vk = VK_F1 + (fn - 1);
            }
            else if (tok.size() == 1 && ((tok[0] >= L'A' && tok[0] <= L'Z') || (tok[0] >= L'a' && tok[0] <= L'z') || (tok[0] >= L'0' && tok[0] <= L'9')))
                vk = (UINT)towupper(tok[0]);
            else if (_wcsicmp(tok.c_str(), L"home") == 0) vk = VK_HOME;
            else if (_wcsicmp(tok.c_str(), L"end") == 0) vk = VK_END;
            else if (_wcsicmp(tok.c_str(), L"insert") == 0) vk = VK_INSERT;
            else if (_wcsicmp(tok.c_str(), L"delete") == 0) vk = VK_DELETE;
            else if (_wcsicmp(tok.c_str(), L"pageup") == 0) vk = VK_PRIOR;
            else if (_wcsicmp(tok.c_str(), L"pagedown") == 0) vk = VK_NEXT;
            else if (_wcsicmp(tok.c_str(), L"pause") == 0) vk = VK_PAUSE;
            else if (_wcsicmp(tok.c_str(), L"space") == 0) vk = VK_SPACE;
        }
        if (plus == std::wstring::npos) break;
        start = plus + 1;
    }
    if ((mods & (MOD_CONTROL | MOD_ALT)) == 0 || vk == 0) return false;
    out = { mods, vk };
    return true;
}

static void ApplyHotkeys(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd)) return;
    UnregisterHotKey(hwnd, HOTKEY_ID);
    UnregisterHotKey(hwnd, HOTKEY_ID_TOGGLE_MOUSE);
    UnregisterHotKey(hwnd, HOTKEY_ID_TOGGLE_KEYBOARD);
    UnregisterHotKey(hwnd, HOTKEY_ID_TOGGLE_CURSOR);

    if (!RegisterHotKey(hwnd, HOTKEY_ID, g_hkExit.mods | MOD_NOREPEAT, g_hkExit.vk)) {
        Log(L"RegisterHotKey(exit) failed, err=%lu, fallback to Ctrl+Alt+F12", GetLastError());
        g_hkExit = { MOD_CONTROL | MOD_ALT, VK_F12 };
        RegisterHotKey(hwnd, HOTKEY_ID, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F12);
    }
    if (!RegisterHotKey(hwnd, HOTKEY_ID_TOGGLE_MOUSE, g_hkMouse.mods | MOD_NOREPEAT, g_hkMouse.vk))
        Log(L"RegisterHotKey(mouse) failed, err=%lu", GetLastError());
    if (!RegisterHotKey(hwnd, HOTKEY_ID_TOGGLE_KEYBOARD, g_hkKeyboard.mods | MOD_NOREPEAT, g_hkKeyboard.vk))
        Log(L"RegisterHotKey(keyboard) failed, err=%lu", GetLastError());
    if (!RegisterHotKey(hwnd, HOTKEY_ID_TOGGLE_CURSOR, g_hkCursor.mods | MOD_NOREPEAT, g_hkCursor.vk))
        Log(L"RegisterHotKey(cursor) failed, err=%lu", GetLastError());
}
enum IpcStateKind : WPARAM { IPC_SET_MOUSE = 1, IPC_SET_KEYBOARD = 2, IPC_SET_CURSOR = 3, IPC_SET_CURSOR_MODE = 4 };

const wchar_t CLASS_NAME[] = L"PrivacyHelperOverlayWnd";

typedef BOOL(WINAPI* PFN_GetWindowBand)(HWND, PDWORD);

static void LogWindowBand()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    auto pGetWindowBand = (PFN_GetWindowBand)GetProcAddress(user32, "GetWindowBand");
    if (!pGetWindowBand)
    {
        Log(L"GetWindowBand not found in user32.dll");
        return;
    }

    DWORD band = 0;
    if (pGetWindowBand(g_hwnd, &band)) {
        g_windowBand.store(band);
        g_windowBandKnown.store(true);
        Log(L"Overlay window band = %lu (1=DESKTOP, 2=UIACCESS)", band);
    }
    else
        Log(L"GetWindowBand failed, err=%lu", GetLastError());
}

// ---------------------------------------------------------------------
// Config loading
// ---------------------------------------------------------------------

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], len);
    return w;
}

static std::wstring TrimWide(std::wstring s)
{
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

static bool g_cfgTracked = false;
static bool g_cfgExisted = false;
static FILETIME g_cfgLastWrite{};
static bool g_imgExisted = false;
static FILETIME g_imgLastWrite{};

static std::wstring GetExeConfigPath()
{
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir = exePath;
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos) dir = dir.substr(0, pos + 1);
    return dir + L"PrivacyHelper.cfg";
}

static std::wstring GetUserConfigPath()
{
    wchar_t localAppData[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    return std::wstring(localAppData) + L"\\PrivacyHelper\\PrivacyHelper.cfg";
}

static std::wstring GetConfigPath()
{
    std::wstring userCfg = GetUserConfigPath();
    if (!userCfg.empty() && GetFileAttributesW(userCfg.c_str()) != INVALID_FILE_ATTRIBUTES)
        return userCfg;
    return GetExeConfigPath();
}

static std::wstring g_lastCfgPath;

static void LoadConfig(bool isReload = false)
{
    std::wstring nextImagePath;
    bool nextHideCursor = true;
    bool nextUseMagnifier = true;
    bool nextBlockMouse = true;
    bool nextBlockKeyboard = true;
    HotkeySpec nextHkToggle{ MOD_CONTROL | MOD_ALT, VK_F9 };
    HotkeySpec nextHkExit{ MOD_CONTROL | MOD_ALT, VK_F12 };
    HotkeySpec nextHkMouse{ MOD_CONTROL | MOD_ALT, VK_F11 };
    HotkeySpec nextHkKeyboard{ MOD_CONTROL | MOD_ALT, VK_F10 };
    HotkeySpec nextHkCursor{ MOD_CONTROL | MOD_ALT, VK_F8 };

    std::wstring cfgPath = GetConfigPath();
    std::ifstream f(cfgPath, std::ios::binary);
    if (!f)
    {
        g_configImagePath.clear();
        g_hideCursorEnabled.store(true);
        g_useMagnifier.store(true);
        g_blockLocalMouse.store(true);
        g_blockLocalKeyboard.store(true);
        if (!isReload) Log(L"No config file at %s, using defaults.", cfgPath.c_str());
        return;
    }

    std::string line;
    bool firstContentLine = true;
    while (std::getline(f, line))
    {
        if (firstContentLine && line.size() >= 3 &&
            (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
            line = line.substr(3);

        std::wstring wline = TrimWide(Utf8ToWide(line));
        if (wline.empty() || wline[0] == L'#' || wline[0] == L';') continue;

        size_t eq = wline.find(L'=');
        if (eq != std::wstring::npos)
        {
            std::wstring key = TrimWide(wline.substr(0, eq));
            std::wstring val = TrimWide(wline.substr(eq + 1));

            if (_wcsicmp(key.c_str(), L"image") != 0)
                val = TrimWide(val.substr(0, val.find_first_of(L"#;")));
            else if (val.size() >= 2 && val.front() == L'"' && val.back() == L'"')
                val = val.substr(1, val.size() - 2);

            if (_wcsicmp(key.c_str(), L"image") == 0)
                nextImagePath = val;
            else if (_wcsicmp(key.c_str(), L"hidecursor") == 0)
                nextHideCursor = (val == L"1" || _wcsicmp(val.c_str(), L"true") == 0);
            else if (_wcsicmp(key.c_str(), L"cursormode") == 0)
                nextUseMagnifier = (_wcsicmp(val.c_str(), L"replace") != 0);
            else if (_wcsicmp(key.c_str(), L"blockmouse") == 0)
                nextBlockMouse = (val == L"1" || _wcsicmp(val.c_str(), L"true") == 0);
            else if (_wcsicmp(key.c_str(), L"blockkeyboard") == 0)
                nextBlockKeyboard = (val == L"1" || _wcsicmp(val.c_str(), L"true") == 0);
            else if (_wcsicmp(key.c_str(), L"hotkey_toggle") == 0)
                ParseHotkeyWide(val, nextHkToggle);
            else if (_wcsicmp(key.c_str(), L"hotkey_exit") == 0)
                ParseHotkeyWide(val, nextHkExit);
            else if (_wcsicmp(key.c_str(), L"hotkey_mouse") == 0)
                ParseHotkeyWide(val, nextHkMouse);
            else if (_wcsicmp(key.c_str(), L"hotkey_keyboard") == 0)
                ParseHotkeyWide(val, nextHkKeyboard);
            else if (_wcsicmp(key.c_str(), L"hotkey_cursor") == 0)
                ParseHotkeyWide(val, nextHkCursor);
        }
        else if (firstContentLine)
        {
            nextImagePath = wline;
        }
        firstContentLine = false;
    }

    g_configImagePath = std::move(nextImagePath);
    g_hideCursorEnabled.store(nextHideCursor);
    g_useMagnifier.store(nextUseMagnifier);
    g_blockLocalMouse.store(nextBlockMouse);
    g_blockLocalKeyboard.store(nextBlockKeyboard);
    g_hkToggle = nextHkToggle;
    g_hkExit = nextHkExit;
    g_hkMouse = nextHkMouse;
    g_hkKeyboard = nextHkKeyboard;
    g_hkCursor = nextHkCursor;
}

static void ClearScaledBgCache()
{
    if (g_cachedBgBmp)
    {
        DeleteObject(g_cachedBgBmp);
        g_cachedBgBmp = nullptr;
    }
    g_cachedBgW = 0;
    g_cachedBgH = 0;
}

static void RebuildScaledBgCache(int targetW, int targetH)
{
    ClearScaledBgCache();
    if (!g_bgImage || targetW <= 0 || targetH <= 0)
        return;

    HDC screenDC = GetDC(nullptr);
    if (!screenDC) return;
    HDC memDC = CreateCompatibleDC(screenDC);
    HBITMAP bmp = CreateCompatibleBitmap(screenDC, targetW, targetH);
    ReleaseDC(nullptr, screenDC);

    if (!memDC || !bmp)
    {
        if (bmp) DeleteObject(bmp);
        if (memDC) DeleteDC(memDC);
        return;
    }

    HGDIOBJ oldObj = SelectObject(memDC, bmp);
    PatBlt(memDC, 0, 0, targetW, targetH, BLACKNESS);

    double imgW = (double)g_bgImage->GetWidth();
    double imgH = (double)g_bgImage->GetHeight();
    if (imgW > 0 && imgH > 0)
    {
        double scaleW = (double)targetW / imgW;
        double scaleH = (double)targetH / imgH;
        double scale = (scaleW < scaleH) ? scaleW : scaleH;
        double drawW = imgW * scale;
        double drawH = imgH * scale;
        double x = ((double)targetW - drawW) / 2.0;
        double y = ((double)targetH - drawH) / 2.0;

        Gdiplus::Graphics g(memDC);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.DrawImage(g_bgImage, (Gdiplus::REAL)x, (Gdiplus::REAL)y, (Gdiplus::REAL)drawW, (Gdiplus::REAL)drawH);
    }

    SelectObject(memDC, oldObj);
    DeleteDC(memDC);

    g_cachedBgBmp = bmp;
    g_cachedBgW = targetW;
    g_cachedBgH = targetH;
}

static void LoadBackgroundImage()
{
    ClearScaledBgCache();
    if (g_bgImage)
    {
        delete g_bgImage;
        g_bgImage = nullptr;
    }

    if (g_configImagePath.empty())
        return;

    DWORD attrs = GetFileAttributesW(g_configImagePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
    {
        Log(L"Background image path does not exist: %s, falling back to black.",
            g_configImagePath.c_str());
        return;
    }

    Gdiplus::Bitmap source(g_configImagePath.c_str());
    if (source.GetLastStatus() != Gdiplus::Ok)
    {
        Log(L"Failed to load image, GDI+ status=%d, falling back to black.",
            (int)source.GetLastStatus());
        return;
    }

    UINT w = source.GetWidth(), h = source.GetHeight();
    g_bgImage = new Gdiplus::Bitmap(w, h, PixelFormat32bppPARGB);
    Gdiplus::Status status = g_bgImage->GetLastStatus();
    if (status == Gdiplus::Ok)
    {
        Gdiplus::Graphics g(g_bgImage);
        status = g.DrawImage(&source, 0, 0, w, h);
    }
    if (status != Gdiplus::Ok)
    {
        Log(L"Failed to copy image, GDI+ status=%d, falling back to black.", (int)status);
        delete g_bgImage;
        g_bgImage = nullptr;
        return;
    }

    RebuildScaledBgCache(GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
    Log(L"Background image loaded: %u x %u", w, h);
}

// ---------------------------------------------------------------------
// System cursor hiding
// ---------------------------------------------------------------------

static const UINT kSystemCursorIds[] = {
    OCR_NORMAL, OCR_IBEAM, OCR_WAIT, OCR_CROSS, OCR_UP,
    OCR_SIZENWSE, OCR_SIZENESW, OCR_SIZEWE, OCR_SIZENS, OCR_SIZEALL,
    OCR_NO, OCR_HAND, OCR_APPSTARTING
};

static HCURSOR CreateBlankCursor()
{
    const int w = 32, h = 32;
    const int maskBytes = (w / 8) * h;
    std::vector<BYTE> andMask(maskBytes, 0xFF);
    std::vector<BYTE> xorMask(maskBytes, 0x00);
    return CreateCursor(GetModuleHandle(nullptr), 0, 0, w, h, andMask.data(), xorMask.data());
}

static void HideSystemCursor()
{
    for (UINT id : kSystemCursorIds)
    {
        HCURSOR h = CreateBlankCursor();
        if (!h)
        {
            Log(L"CreateBlankCursor failed for id=%u, err=%lu", id, GetLastError());
            continue;
        }
        if (!SetSystemCursor(h, id))
        {
            Log(L"SetSystemCursor failed for id=%u, err=%lu", id, GetLastError());
            DestroyCursor(h);
        }
    }
    Log(L"System cursor hidden.");
}

static void RestoreSystemCursor()
{
    SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, 0);
    Log(L"System cursor restored to default.");
}

static void ApplyCursorState()
{
    int want = !g_hideCursorEnabled ? 0 : (g_useMagnifier ? 2 : 1);
    int have = g_cursorApplied.load();

    if (have == 1 && want != 1)
        RestoreSystemCursor();
    if (have == 2 && want != 2)
    {
        MagShowSystemCursor(TRUE);
        MagUninitialize();
    }

    if (want == 1)
    {
        HideSystemCursor();
    }
    else if (want == 2)
    {
        if (have != 2)
        {
            if (!MagInitialize())
            {
                Log(L"MagInitialize failed, err=%lu", GetLastError());
                want = 0;
            }
            else if (!MagShowSystemCursor(FALSE))
            {
                Log(L"MagShowSystemCursor failed, err=%lu", GetLastError());
                MagUninitialize();
                want = 0;
            }
        }
        else if (!MagShowSystemCursor(FALSE))
        {
            Log(L"MagShowSystemCursor re-apply failed (err=%lu), reinitializing Magnifier...", GetLastError());
            MagUninitialize();
            if (MagInitialize() && MagShowSystemCursor(FALSE))
            {
                Log(L"Magnifier cursor hiding self-healed.");
            }
            else
            {
                MagUninitialize();
                want = 0;
            }
        }
    }
    g_cursorApplied.store(want);
}

static bool FileTimeEquals(const FILETIME& a, const FILETIME& b)
{
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

static void SnapshotConfigAndImageTimes()
{
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::wstring cfgPath = GetConfigPath();
    if (GetFileAttributesExW(cfgPath.c_str(), GetFileExInfoStandard, &fad))
    {
        g_cfgExisted = true;
        g_cfgLastWrite = fad.ftLastWriteTime;
    }
    else
    {
        g_cfgExisted = false;
        g_cfgLastWrite = {};
    }

    if (!g_configImagePath.empty() &&
        GetFileAttributesExW(g_configImagePath.c_str(), GetFileExInfoStandard, &fad))
    {
        g_imgExisted = true;
        g_imgLastWrite = fad.ftLastWriteTime;
    }
    else
    {
        g_imgExisted = false;
        g_imgLastWrite = {};
    }
    g_lastCfgPath = cfgPath;
    g_cfgTracked = true;
}

static void CheckConfigHotReload()
{
    if (!g_cfgTracked)
    {
        SnapshotConfigAndImageTimes();
        return;
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    std::wstring cfgPath = GetConfigPath();
    bool cfgNowExists = GetFileAttributesExW(cfgPath.c_str(), GetFileExInfoStandard, &fad) != FALSE;
    bool cfgChanged = (cfgPath != g_lastCfgPath) || (cfgNowExists != g_cfgExisted) ||
        (cfgNowExists && !FileTimeEquals(fad.ftLastWriteTime, g_cfgLastWrite));

    bool imgChanged = false;
    if (!g_configImagePath.empty())
    {
        bool imgNowExists = GetFileAttributesExW(g_configImagePath.c_str(), GetFileExInfoStandard, &fad) != FALSE;
        imgChanged = (imgNowExists != g_imgExisted) ||
            (imgNowExists && !FileTimeEquals(fad.ftLastWriteTime, g_imgLastWrite));
    }

    if (!cfgChanged && !imgChanged)
        return;

    std::wstring prevImg = g_configImagePath;
    bool prevHideCursor = g_hideCursorEnabled;
    bool prevMagnifier = g_useMagnifier;
    HotkeySpec prevExit = g_hkExit, prevMouse = g_hkMouse, prevKbd = g_hkKeyboard, prevCur = g_hkCursor;

    if (cfgChanged)
    {
        Log(L"Config file change detected, hot-reloading PrivacyHelper.cfg...");
        LoadConfig(true);
    }

    if ((prevImg == g_configImagePath && imgChanged) || prevImg != g_configImagePath)
    {
        LoadBackgroundImage();
        if (g_hwnd && IsWindow(g_hwnd))
            InvalidateRect(g_hwnd, nullptr, TRUE);
    }

    if (prevHideCursor != g_hideCursorEnabled || prevMagnifier != g_useMagnifier)
        ApplyCursorState();
    if (prevExit != g_hkExit || prevMouse != g_hkMouse || prevKbd != g_hkKeyboard || prevCur != g_hkCursor)
        ApplyHotkeys(g_hwnd);

    SnapshotConfigAndImageTimes();
}

static void KeepTopmost()
{
    if (!g_hwnd || !IsWindow(g_hwnd))
        return;

    SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void ResizeOverlayToVirtualScreen()
{
    if (!g_hwnd || !IsWindow(g_hwnd))
        return;

    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (g_bgImage && (g_cachedBgW != w || g_cachedBgH != h))
        RebuildScaledBgCache(w, h);

    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, w, h,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);

    InvalidateRect(g_hwnd, nullptr, TRUE);
}

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD)
{
    if (!g_hwnd || !IsWindow(g_hwnd) || hwnd == g_hwnd)
        return;
    PostMessage(g_hwnd, WM_RESTORE_TOPMOST, 0, 0);
}

static void InstallHooks()
{
    g_hookForeground = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
        nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
}

static void RemoveHooks()
{
    if (g_hookForeground) UnhookWinEvent(g_hookForeground);
    g_hookForeground = nullptr;
}

// ---------------------------------------------------------------------
// Low-level mouse hook
// ---------------------------------------------------------------------

static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION)
    {
        MSLLHOOKSTRUCT* info = (MSLLHOOKSTRUCT*)lParam;
        bool injected = (info->flags & LLMHF_INJECTED) != 0;

        if (g_mouseTestLogging.load())
        {
            static ULONGLONG s_lastMoveLog = 0;
            ULONGLONG now = GetTickCount64();
            if (wParam != WM_MOUSEMOVE || now - s_lastMoveLog >= 100)
            {
                if (wParam == WM_MOUSEMOVE) s_lastMoveLog = now;
                Log(L"mouse evt=%zu x=%ld y=%ld injected=%d",
                    (size_t)wParam, (long)info->pt.x, (long)info->pt.y, injected ? 1 : 0);
            }
        }
        else if (g_blockLocalMouse.load() && !injected)
        {
            return 1;
        }
    }
    return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
}

static void InstallMouseHook()
{
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouseProc, nullptr, 0);
    if (!g_mouseHook)
        Log(L"SetWindowsHookExW(WH_MOUSE_LL) failed, err=%lu", GetLastError());
}

static void RemoveMouseHook()
{
    if (g_mouseHook)
    {
        UnhookWindowsHookEx(g_mouseHook);
        g_mouseHook = nullptr;
    }
}

static int RunMouseTestMode()
{
    g_mouseTestLogging.store(true);
    InstallMouseHook();
    Log(L"=== Mouse diagnostic mode started (20s) ===");
    Log(L"Move the local physical mouse first, then move/click via the remote client to compare injected flags.");

    UINT_PTR timerId = SetTimer(nullptr, 0, 20000, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.hwnd == nullptr && msg.message == WM_TIMER && msg.wParam == timerId)
            break;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    KillTimer(nullptr, timerId);
    RemoveMouseHook();
    Log(L"=== Mouse diagnostic mode ended ===");
    return 0;
}

// ---------------------------------------------------------------------
// Low-level keyboard hook
// ---------------------------------------------------------------------

static bool MatchesHotkeyPress(const HotkeySpec& hk, DWORD vkCode)
{
    if (hk.vk == 0 || hk.vk != vkCode) return false;
    if ((hk.mods & MOD_CONTROL) && !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) return false;
    if ((hk.mods & MOD_ALT) && !(GetAsyncKeyState(VK_MENU) & 0x8000)) return false;
    if ((hk.mods & MOD_SHIFT) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) return false;
    return true;
}

static bool IsExemptKey(DWORD vkCode)
{
    switch (vkCode)
    {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU:    case VK_LMENU:    case VK_RMENU:
    case VK_SHIFT:   case VK_LSHIFT:   case VK_RSHIFT:
        return true;
    default:
        return MatchesHotkeyPress(g_hkToggle, vkCode)
            || MatchesHotkeyPress(g_hkExit, vkCode)
            || MatchesHotkeyPress(g_hkMouse, vkCode)
            || MatchesHotkeyPress(g_hkKeyboard, vkCode)
            || MatchesHotkeyPress(g_hkCursor, vkCode);
    }
}

static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION)
    {
        KBDLLHOOKSTRUCT* info = (KBDLLHOOKSTRUCT*)lParam;
        bool injected = (info->flags & LLKHF_INJECTED) != 0;
        bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
        BYTE vkIdx = (BYTE)(info->vkCode & 0xFF);

        if (g_keyboardTestLogging.load())
        {
            Log(L"key evt=%zu vk=%lu scan=%lu injected=%d",
                (size_t)wParam, info->vkCode, info->scanCode, injected ? 1 : 0);
        }
        else if (!injected)
        {
            if (isKeyUp)
            {
                if (g_blockedKeyDown[vkIdx])
                {
                    g_blockedKeyDown[vkIdx] = false;
                    return 1;
                }
            }
            else if (g_blockLocalKeyboard.load() && !IsExemptKey(info->vkCode))
            {
                g_blockedKeyDown[vkIdx] = true;
                return 1;
            }
        }
    }
    return CallNextHookEx(g_keyboardHook, nCode, wParam, lParam);
}

static void InstallKeyboardHook()
{
    memset(g_blockedKeyDown, 0, sizeof(g_blockedKeyDown));
    g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, nullptr, 0);
    if (!g_keyboardHook)
        Log(L"SetWindowsHookExW(WH_KEYBOARD_LL) failed, err=%lu", GetLastError());
}

static void RemoveKeyboardHook()
{
    if (g_keyboardHook)
    {
        UnhookWindowsHookEx(g_keyboardHook);
        g_keyboardHook = nullptr;
    }
}

static int RunKeyboardTestMode()
{
    g_keyboardTestLogging.store(true);
    InstallKeyboardHook();
    Log(L"=== Keyboard diagnostic mode started (20s) ===");
    Log(L"Press a few local physical keys first, then press keys via the remote client to compare injected flags.");

    UINT_PTR timerId = SetTimer(nullptr, 0, 20000, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.hwnd == nullptr && msg.message == WM_TIMER && msg.wParam == timerId)
            break;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    KillTimer(nullptr, timerId);
    RemoveKeyboardHook();
    Log(L"=== Keyboard diagnostic mode ended ===");
    return 0;
}

static PSECURITY_DESCRIPTOR CreateMediumUserPipeSD()
{
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) return nullptr;
    DWORD len = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &len);
    std::vector<BYTE> buf(len);
    PSECURITY_DESCRIPTOR pSD = nullptr;
    if (len > 0 && GetTokenInformation(hToken, TokenUser, buf.data(), len, &len)) {
        TOKEN_USER* tu = (TOKEN_USER*)buf.data();
        LPWSTR sidStr = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &sidStr)) {
            std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;";
            sddl += sidStr;
            sddl += L")S:(ML;;NW;;;ME)";
            ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &pSD, nullptr);
            LocalFree(sidStr);
        }
    }
    CloseHandle(hToken);
    return pSD;
}

static DWORD WINAPI IpcServerThread(LPVOID)
{
    static const bool s_uiAccess = HasUIAccess();
    PSECURITY_DESCRIPTOR pSD = CreateMediumUserPipeSD();
    SECURITY_ATTRIBUTES sa{ sizeof(sa), pSD, FALSE };

    HANDLE hPipe = CreateNamedPipeW(
        IPC_PIPE_NAME, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 2048, 2048, 0, pSD ? &sa : nullptr);

    if (hPipe == INVALID_HANDLE_VALUE)
    {
        Log(L"CreateNamedPipeW failed, err=%lu", GetLastError());
        if (pSD) LocalFree(pSD);
        return 0;
    }

    while (g_ipcRunning.load())
    {
        BOOL connected = ConnectNamedPipe(hPipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!g_ipcRunning.load())
            break;
        if (!connected)
        {
            DisconnectNamedPipe(hPipe);
            Sleep(50);
            continue;
        }

        char req[256]{};
        DWORD bytesRead = 0;
        if (ReadFile(hPipe, req, sizeof(req) - 1, &bytesRead, nullptr) && bytesRead > 0)
        {
            std::string cmd(req, bytesRead);
            while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' '))
                cmd.pop_back();

            bool stopping = false;
            if (g_hwnd && IsWindow(g_hwnd))
            {
                DWORD_PTR res = 0;
                if (cmd == "STOP") {
                    stopping = true;
                    PostMessageW(g_hwnd, WM_HOTKEY, HOTKEY_ID, 0);
                } else if (cmd == "SET_MOUSE 0" || cmd == "SET_MOUSE 1") {
                    SendMessageTimeoutW(g_hwnd, WM_IPC_SET_STATE, IPC_SET_MOUSE, cmd.back() == '1' ? 1 : 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &res);
                } else if (cmd == "SET_KEYBOARD 0" || cmd == "SET_KEYBOARD 1") {
                    SendMessageTimeoutW(g_hwnd, WM_IPC_SET_STATE, IPC_SET_KEYBOARD, cmd.back() == '1' ? 1 : 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &res);
                } else if (cmd == "SET_CURSOR 0" || cmd == "SET_CURSOR 1") {
                    SendMessageTimeoutW(g_hwnd, WM_IPC_SET_STATE, IPC_SET_CURSOR, cmd.back() == '1' ? 1 : 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &res);
                } else if (cmd == "SET_CURSOR_MODE magnify" || cmd == "SET_CURSOR_MODE replace") {
                    LPARAM isMag = (cmd.find("magnify") != std::string::npos) ? 1 : 0;
                    SendMessageTimeoutW(g_hwnd, WM_IPC_SET_STATE, IPC_SET_CURSOR_MODE, isMag, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1500, &res);
                }
            }

            int remainingSec = 0;
            if (g_testMode && !stopping) {
                ULONGLONG start = g_testStartTick.load();
                if (start != 0) {
                    ULONGLONG elapsed = GetTickCount64() - start;
                    remainingSec = (elapsed >= 10000) ? 0 : (int)((10000 - elapsed + 999) / 1000);
                }
            }

            char resp[704]{};
            int len = snprintf(
                resp, sizeof(resp),
                "{\"running\":%s,\"pid\":%lu,\"uiAccess\":%s,\"windowBand\":%lu,\"windowBandKnown\":%s,"
                "\"testMode\":%s,\"remainingSec\":%d,"
                "\"blockMouse\":%s,\"blockKeyboard\":%s,\"hideCursor\":%s,"
                "\"cursorMode\":\"%s\",\"virtualScreen\":{\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}}",
                stopping ? "false" : "true",
                GetCurrentProcessId(),
                s_uiAccess ? "true" : "false",
                g_windowBand.load(),
                g_windowBandKnown.load() ? "true" : "false",
                g_testMode ? "true" : "false",
                remainingSec,
                g_blockLocalMouse.load() ? "true" : "false",
                g_blockLocalKeyboard.load() ? "true" : "false",
                g_hideCursorEnabled.load() ? "true" : "false",
                g_useMagnifier.load() ? "magnify" : "replace",
                GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));

            if (len > 0) {
                DWORD written = 0;
                WriteFile(hPipe, resp, (DWORD)len, &written, nullptr);
                FlushFileBuffers(hPipe);
            }
        }
        DisconnectNamedPipe(hPipe);
    }

    CloseHandle(hPipe);
    if (pSD) LocalFree(pSD);
    return 0;
}

static DWORD WINAPI WatchdogThread(LPVOID)
{
    ULONGLONG prevTick = GetTickCount64();
    for (;;)
    {
        Sleep(1000);
        ULONGLONG now = GetTickCount64();

        if (now - prevTick > 2500)
            g_lastHeartbeat.store(now);
        prevTick = now;

        ULONGLONG last = g_lastHeartbeat.load();
        if (last != 0 && now > last && now - last > 8000)
        {
            Log(L"Watchdog: no heartbeat for 5s, force exiting.");
            if (g_cursorApplied.load() == 1)
                RestoreSystemCursor();
            TerminateProcess(GetCurrentProcess(), 1);
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        SetTimer(hwnd, TIMER_HEARTBEAT, 500, nullptr);
        SetTimer(hwnd, TIMER_MONITOR, 1000, nullptr);
        if (g_testMode) {
            g_testStartTick.store(GetTickCount64());
            SetTimer(hwnd, TIMER_AUTOCLOSE, 10000, nullptr);
        }
        g_wtsRegistered = (WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION) != FALSE);
        return 0;

    case WM_PAINT:
    {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int cw = rc.right - rc.left;
        int ch = rc.bottom - rc.top;

        if (g_cachedBgBmp && g_cachedBgW == cw && g_cachedBgH == ch)
        {
            HDC memDC = CreateCompatibleDC(hdc);
            if (memDC)
            {
                HGDIOBJ oldObj = SelectObject(memDC, g_cachedBgBmp);
                BitBlt(hdc, 0, 0, cw, ch, memDC, 0, 0, SRCCOPY);
                SelectObject(memDC, oldObj);
                DeleteDC(memDC);
                EndPaint(hwnd, &ps);
                return 0;
            }
        }

        FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        if (g_bgImage && cw > 0 && ch > 0)
        {
            Gdiplus::Graphics g(hdc);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            double imgW = (double)g_bgImage->GetWidth();
            double imgH = (double)g_bgImage->GetHeight();
            if (imgW > 0 && imgH > 0)
            {
                double scaleW = (double)cw / imgW;
                double scaleH = (double)ch / imgH;
                double scale = (scaleW < scaleH) ? scaleW : scaleH;
                double drawW = imgW * scale;
                double drawH = imgH * scale;
                double x = ((double)cw - drawW) / 2.0;
                double y = ((double)ch - drawH) / 2.0;
                g.DrawImage(g_bgImage, (Gdiplus::REAL)x, (Gdiplus::REAL)y, (Gdiplus::REAL)drawW, (Gdiplus::REAL)drawH);
            }
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_HEARTBEAT)
        {
            g_lastHeartbeat.store(GetTickCount64());
            if (GetTopWindow(nullptr) != g_hwnd)
                KeepTopmost();
        }
        else if (wParam == TIMER_MONITOR)
        {
            static int oldX = INT_MIN, oldY = INT_MIN, oldW = -1, oldH = -1;
            int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            if (vx != oldX || vy != oldY || vw != oldW || vh != oldH)
            {
                oldX = vx; oldY = vy; oldW = vw; oldH = vh;
                ResizeOverlayToVirtualScreen();
            }
            CheckConfigHotReload();
        }
        else if (wParam == TIMER_AUTOCLOSE)
        {
            Log(L"Test mode: 10s elapsed, auto closing.");
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_DISPLAYCHANGE:
        ResizeOverlayToVirtualScreen();
        return 0;

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETCURSORS && g_cursorApplied.load() != 0)
            ApplyCursorState();
        return 0;

    case WM_THEMECHANGED:
        if (g_cursorApplied.load() != 0)
            ApplyCursorState();
        return 0;

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC)
        {
            g_lastHeartbeat.store(GetTickCount64());
            ResizeOverlayToVirtualScreen();
            ApplyCursorState();
        }
        return TRUE;

    case WM_WTSSESSION_CHANGE:
        if (wParam == WTS_CONSOLE_CONNECT || wParam == WTS_REMOTE_CONNECT ||
            wParam == WTS_SESSION_UNLOCK || wParam == WTS_REMOTE_DISCONNECT)
        {
            g_lastHeartbeat.store(GetTickCount64());
            ResizeOverlayToVirtualScreen();
            if (g_cursorApplied.load() != 0 || g_hideCursorEnabled.load())
                ApplyCursorState();
            Log(L"Session state changed (evt=%zu), refreshed overlay & cursor state.", (size_t)wParam);
        }
        return 0;

    case WM_RESTORE_TOPMOST:
        KeepTopmost();
        return 0;

    case WM_IPC_SET_STATE:
    {
        bool val = (lParam != 0);
        if (wParam == IPC_SET_MOUSE) {
            g_blockLocalMouse.store(val);
            Log(L"Mouse block set to %d via IPC", val ? 1 : 0);
        } else if (wParam == IPC_SET_KEYBOARD) {
            g_blockLocalKeyboard.store(val);
            Log(L"Keyboard block set to %d via IPC", val ? 1 : 0);
        } else if (wParam == IPC_SET_CURSOR) {
            g_hideCursorEnabled.store(val);
            ApplyCursorState();
            Log(L"Cursor hiding set to %d via IPC", val ? 1 : 0);
        } else if (wParam == IPC_SET_CURSOR_MODE) {
            g_useMagnifier.store(val);
            ApplyCursorState();
            Log(L"Cursor mode set to %s via IPC", val ? L"magnify" : L"replace");
        }
        return 0;
    }

    case WM_HOTKEY:
        if (wParam == HOTKEY_ID)
        {
            DestroyWindow(hwnd);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_MOUSE)
        {
            bool newState = !g_blockLocalMouse.load();
            g_blockLocalMouse.store(newState);
            Log(L"Mouse block toggled to %d via hotkey", newState ? 1 : 0);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_KEYBOARD)
        {
            bool newState = !g_blockLocalKeyboard.load();
            g_blockLocalKeyboard.store(newState);
            Log(L"Keyboard block toggled to %d via hotkey", newState ? 1 : 0);
        }
        else if (wParam == HOTKEY_ID_TOGGLE_CURSOR)
        {
            g_hideCursorEnabled = !g_hideCursorEnabled;
            ApplyCursorState();
            Log(L"Cursor hiding toggled to %d via hotkey", g_hideCursorEnabled ? 1 : 0);
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_HEARTBEAT);
        KillTimer(hwnd, TIMER_MONITOR);
        KillTimer(hwnd, TIMER_AUTOCLOSE);
        if (g_wtsRegistered)
        {
            WTSUnRegisterSessionNotification(hwnd);
            g_wtsRegistered = false;
        }
        RemoveHooks();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

static int RunOverlay(HINSTANCE hInstance)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiplusStartupInput, nullptr) != Gdiplus::Ok)
        Log(L"GdiplusStartup failed, background image feature will be unavailable.");

    LoadConfig(false);
    LoadBackgroundImage();
    SnapshotConfigAndImageTimes();

    WNDCLASS wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    if (!RegisterClass(&wc))
    {
        Log(L"RegisterClass failed, err=%lu", GetLastError());
        return 1;
    }

    DWORD dwStyle = WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS;
    DWORD dwExStyle = WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE;

    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    g_hwnd = CreateWindowEx(dwExStyle, CLASS_NAME, nullptr, dwStyle,
        x, y, w, h, nullptr, nullptr, hInstance, nullptr);

    if (!g_hwnd)
    {
        Log(L"CreateWindowEx failed, err=%lu", GetLastError());
        return 1;
    }

    if (!SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA))
        Log(L"SetLayeredWindowAttributes failed, err=%lu", GetLastError());

    if (!SetWindowDisplayAffinity(g_hwnd, WDA_EXCLUDEFROMCAPTURE))
    {
        Log(L"SetWindowDisplayAffinity failed, err=%lu (requires Windows 10 2004+)", GetLastError());
        DestroyWindow(g_hwnd);
        return 1;
    }

    BOOL excludeFromPeek = TRUE;
    HRESULT hrPeek = DwmSetWindowAttribute(
        g_hwnd, DWMWA_EXCLUDED_FROM_PEEK, &excludeFromPeek, sizeof(excludeFromPeek));
    if (FAILED(hrPeek))
        Log(L"DwmSetWindowAttribute(DWMWA_EXCLUDED_FROM_PEEK) failed, hr=0x%08lX", hrPeek);

    ApplyHotkeys(g_hwnd);

    ShowWindow(g_hwnd, SW_SHOW);
    KeepTopmost();
    LogWindowBand();
    InstallHooks();
    InstallMouseHook();
    InstallKeyboardHook();
    ApplyCursorState();
    Log(L"Overlay active (mouseBlock=%d, keyBlock=%d, hideCursor=%d).",
        g_blockLocalMouse.load() ? 1 : 0, g_blockLocalKeyboard.load() ? 1 : 0, g_hideCursorEnabled.load() ? 1 : 0);

    g_lastHeartbeat.store(GetTickCount64());
    HANDLE hWatchdog = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);
    if (hWatchdog)
        CloseHandle(hWatchdog);
    else
        Log(L"CreateThread(WatchdogThread) failed, err=%lu", GetLastError());

    g_ipcRunning.store(true);
    HANDLE hIpc = CreateThread(nullptr, 0, IpcServerThread, nullptr, 0, nullptr);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    g_ipcRunning.store(false);
    HANDLE hWake = CreateFileW(IPC_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hWake != INVALID_HANDLE_VALUE) CloseHandle(hWake);
    if (hIpc)
    {
        WaitForSingleObject(hIpc, 500);
        CloseHandle(hIpc);
    }

    UnregisterHotKey(g_hwnd, HOTKEY_ID);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_MOUSE);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_KEYBOARD);
    UnregisterHotKey(g_hwnd, HOTKEY_ID_TOGGLE_CURSOR);
    RemoveMouseHook();
    RemoveKeyboardHook();
    g_hideCursorEnabled = false;
    ApplyCursorState();

    ClearScaledBgCache();
    if (g_bgImage)
    {
        delete g_bgImage;
        g_bgImage = nullptr;
    }
    if (g_gdiplusToken)
    {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }

    return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int)
{
    std::wstring cmdLine = GetCommandLineW();

    if (cmdLine.find(L"-r mousetest") != std::wstring::npos)
        return RunMouseTestMode();

    if (cmdLine.find(L"-r keyboardtest") != std::wstring::npos)
        return RunKeyboardTestMode();

    if (cmdLine.find(L"-r restorecursor") != std::wstring::npos)
    {
        RestoreSystemCursor();
        return 0;
    }

    g_testMode = cmdLine.find(L"-r test") != std::wstring::npos;
    bool uiAccess = HasUIAccess();
    Log(L"Started with manifest UIAccess=%d, testMode=%d", (int)uiAccess, (int)g_testMode);
    if (!uiAccess)
    {
        Log(L"Warning: UIAccess is 0. Ensure binary is signed with a trusted cert "
            L"and launched from a secure directory (e.g., C:\\Program Files\\).");
    }

    PSECURITY_DESCRIPTOR pMutexSD = CreateMediumUserPipeSD();
    SECURITY_ATTRIBUTES mutexSA{ sizeof(mutexSA), pMutexSD, FALSE };
    HANDLE hMutex = CreateMutexW(pMutexSD ? &mutexSA : nullptr, FALSE, L"Local\\PrivacyHelperSingleInstance");
    DWORD mutexErr = GetLastError();
    if (pMutexSD) LocalFree(pMutexSD);
    if ((!hMutex && mutexErr == ERROR_ACCESS_DENIED) || (hMutex && mutexErr == ERROR_ALREADY_EXISTS))
    {
        Log(L"Another instance is already running (err=%lu), exiting.", mutexErr);
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    int rc = RunOverlay(hInstance);
    if (hMutex) CloseHandle(hMutex);
    return rc;
}