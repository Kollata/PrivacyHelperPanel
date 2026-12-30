// PrivacyHelperElevator.cpp
//
// A minimal Windows Service running as LocalSystem. When asked over a local
// named pipe, relaunches PrivacyHelper.exe on the calling client's session
// with TokenUIAccess forced to 1.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <sddl.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdio>

#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "advapi32.lib")

static const wchar_t* kServiceName = L"PrivacyHelperElevator";
static const wchar_t* kPipeName = L"\\\\.\\pipe\\PrivacyHelperElevator";

static SERVICE_STATUS gStatus{};
static SERVICE_STATUS_HANDLE gStatusHandle = nullptr;
static HANDLE gStopEvent = nullptr;
static std::mutex gLogMutex;

static std::wstring GetCoreDir()
{
    wchar_t self[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
    {
        std::wstring path(self, n);
        size_t pos = path.find_last_of(L"\\/");
        if (pos != std::wstring::npos)
            return path.substr(0, pos);
    }
    return L"C:\\Program Files\\PrivacyHelper";
}

// Fixed, closed vocabulary. Never derive paths/args from client input.
static const wchar_t* ModeToArgs(const std::wstring& mode)
{
    if (mode == L"run") return L"-r run";
    if (mode == L"test") return L"-r test";
    if (mode == L"mousetest") return L"-r mousetest";
    if (mode == L"keyboardtest") return L"-r keyboardtest";
    if (mode == L"restorecursor") return L"-r restorecursor";
    return nullptr;
}

static bool EnsureLogDirSecured()
{
    const wchar_t* dirPath = L"C:\\ProgramData\\PrivacyHelper";
    PSECURITY_DESCRIPTOR sd = nullptr;
    const wchar_t* sddl = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FR;;;BU)";
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr))
    {
        SECURITY_ATTRIBUTES sa{ sizeof(sa), sd, FALSE };
        CreateDirectoryW(dirPath, &sa);
        LocalFree(sd);
    }
    else
    {
        CreateDirectoryW(dirPath, nullptr);
    }
    DWORD attrs = GetFileAttributesW(dirPath);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

static void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(gLogMutex);
    if (!EnsureLogDirSecured())
        return;

    const wchar_t* logPath = L"C:\\ProgramData\\PrivacyHelper\\Elevator.log";
    DWORD attrs = GetFileAttributesW(logPath);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return;

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(logPath, GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh > 0 || fad.nFileSizeLow > 1024 * 1024))
    {
        MoveFileExW(logPath, L"C:\\ProgramData\\PrivacyHelper\\Elevator.log.old", MOVEFILE_REPLACE_EXISTING);
    }

    FILE* f = nullptr;
    if (_wfopen_s(&f, logPath, L"a, ccs=UTF-8") == 0 && f)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fwprintf(f, L"[%04d-%02d-%02d %02d:%02d:%02d] %s\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, buf);
        fclose(f);
    }
}

static bool EnableTcbPrivilege()
{
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
        return false;
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, SE_TCB_NAME, &luid)) { CloseHandle(hToken); return false; }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr) != 0
              && GetLastError() != ERROR_NOT_ALL_ASSIGNED;
    CloseHandle(hToken);
    return ok;
}

static std::wstring RelaunchWithUIAccess(const std::wstring& mode, DWORD sessionId)
{
    const wchar_t* args = ModeToArgs(mode);
    if (!args)
    {
        Log(L"Rejected unknown mode: %s", mode.c_str());
        return L"ERR:unknown_mode";
    }

    std::wstring coreDir = GetCoreDir();
    std::wstring coreExe = coreDir + L"\\PrivacyHelper.exe";
    if (GetFileAttributesW(coreExe.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        Log(L"Core exe missing at %s", coreExe.c_str());
        return L"ERR:core_missing";
    }

    if (!EnableTcbPrivilege())
    {
        Log(L"EnablePrivilege(SeTcb) failed, err=%lu", GetLastError());
        return L"ERR:privilege";
    }

    Log(L"Target session id = %lu", sessionId);

    HANDLE hUserTokenRaw = nullptr;
    if (!WTSQueryUserToken(sessionId, &hUserTokenRaw))
    {
        Log(L"WTSQueryUserToken failed, err=%lu", GetLastError());
        return L"ERR:query_token";
    }

    HANDLE hDup = nullptr;
    BOOL dupOk = DuplicateTokenEx(hUserTokenRaw, MAXIMUM_ALLOWED, nullptr,
        SecurityImpersonation, TokenPrimary, &hDup);
    CloseHandle(hUserTokenRaw);
    if (!dupOk)
    {
        Log(L"DuplicateTokenEx failed, err=%lu", GetLastError());
        return L"ERR:duplicate_token";
    }

    DWORD want = 1;
    if (!SetTokenInformation(hDup, TokenUIAccess, &want, sizeof(want)))
    {
        DWORD err = GetLastError();
        Log(L"SetTokenInformation(TokenUIAccess) failed, err=%lu", err);
        CloseHandle(hDup);
        return L"ERR:set_uiaccess";
    }

    LPVOID envBlock = nullptr;
    if (!CreateEnvironmentBlock(&envBlock, hDup, FALSE))
        envBlock = nullptr;

    std::wstring cmd = L"\"" + coreExe + L"\" " + args;
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
    PROCESS_INFORMATION pi{};

    DWORD flags = envBlock ? CREATE_UNICODE_ENVIRONMENT : 0;
    BOOL ok = CreateProcessAsUserW(
        hDup, coreExe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
        flags, envBlock, coreDir.c_str(), &si, &pi);

    std::wstring result;
    if (!ok)
    {
        DWORD err = GetLastError();
        Log(L"CreateProcessAsUserW failed, err=%lu", err);
        result = L"ERR:create_process:" + std::to_wstring(err);
    }
    else
    {
        Log(L"Relaunched core (mode=%s) as PID=%lu", mode.c_str(), pi.dwProcessId);
        result = L"OK:" + std::to_wstring(pi.dwProcessId);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }

    if (envBlock) DestroyEnvironmentBlock(envBlock);
    CloseHandle(hDup);
    return result;
}

static HANDLE CreateRestrictedPipe()
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    // AU gets read/write data & attributes (0x0012019B), explicitly excluding FILE_CREATE_PIPE_INSTANCE (0x0004).
    const wchar_t* sddl = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0012019B;;;AU)S:(ML;;NW;;;ME)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr))
    {
        Log(L"ConvertStringSecurityDescriptor failed, err=%lu", GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES sa{ sizeof(sa), sd, FALSE };

    HANDLE h = CreateNamedPipeW(
        kPipeName,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        512, 512, 0, &sa);

    DWORD err = GetLastError();
    LocalFree(sd);
    SetLastError(err);
    return h;
}

static bool ReadPipeOverlapped(HANDLE hPipe, void* buf, DWORD bufSize, DWORD* outRead)
{
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;

    DWORD read = 0;
    BOOL ok = ReadFile(hPipe, buf, bufSize, &read, &ov);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && err == ERROR_IO_PENDING)
    {
        HANDLE hs[2] = { ov.hEvent, gStopEvent };
        if (WaitForMultipleObjects(2, hs, FALSE, 5000) == WAIT_OBJECT_0)
        {
            ok = GetOverlappedResult(hPipe, &ov, &read, FALSE);
            err = ok ? ERROR_SUCCESS : GetLastError();
        }
        else
        {
            CancelIoEx(hPipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
            err = ERROR_OPERATION_ABORTED;
        }
    }
    CloseHandle(ov.hEvent);
    if (outRead) *outRead = read;
    SetLastError(err);
    return ok != FALSE;
}

static bool WritePipeOverlapped(HANDLE hPipe, const void* buf, DWORD len)
{
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(hPipe, buf, len, &written, &ov);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && err == ERROR_IO_PENDING)
    {
        HANDLE hs[2] = { ov.hEvent, gStopEvent };
        if (WaitForMultipleObjects(2, hs, FALSE, 5000) == WAIT_OBJECT_0)
        {
            ok = GetOverlappedResult(hPipe, &ov, &written, FALSE);
            err = ok ? ERROR_SUCCESS : GetLastError();
        }
        else
        {
            CancelIoEx(hPipe, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
            err = ERROR_OPERATION_ABORTED;
        }
    }
    CloseHandle(ov.hEvent);
    SetLastError(err);
    return ok != FALSE;
}

static void ServiceWorkerLoop()
{
    Log(L"Elevator worker loop starting. Pipe: %s", kPipeName);
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    while (WaitForSingleObject(gStopEvent, 0) != WAIT_OBJECT_0)
    {
        if (hPipe == INVALID_HANDLE_VALUE)
        {
            hPipe = CreateRestrictedPipe();
            if (hPipe == INVALID_HANDLE_VALUE)
            {
                Log(L"CreateNamedPipe failed, err=%lu. Retrying in 5s.", GetLastError());
                if (WaitForSingleObject(gStopEvent, 5000) == WAIT_OBJECT_0) break;
                continue;
            }
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent)
        {
            Sleep(50);
            continue;
        }

        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected)
        {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                HANDLE waitHandles[2] = { ov.hEvent, gStopEvent };
                DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0)
                {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(hPipe, &ov, &dummy, FALSE);
                }
                else
                {
                    CancelIoEx(hPipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(hPipe, &ov, &dummy, TRUE);
                    CloseHandle(ov.hEvent);
                    break;
                }
            }
            else if (err == ERROR_PIPE_CONNECTED)
            {
                connected = TRUE;
            }
            else
            {
                Log(L"ConnectNamedPipe failed, err=%lu", err);
                CloseHandle(ov.hEvent);
                CloseHandle(hPipe);
                hPipe = INVALID_HANDLE_VALUE;
                continue;
            }
        }
        CloseHandle(ov.hEvent);

        if (!connected)
        {
            DisconnectNamedPipe(hPipe);
            continue;
        }

        ULONG clientPid = 0;
        DWORD sessionId = 0xFFFFFFFF;
        if (GetNamedPipeClientProcessId(hPipe, &clientPid))
        {
            if (!ProcessIdToSessionId(clientPid, &sessionId))
                Log(L"ProcessIdToSessionId(%lu) failed, err=%lu", clientPid, GetLastError());
        }
        else
        {
            Log(L"GetNamedPipeClientProcessId failed, err=%lu", GetLastError());
        }

        wchar_t buf[256]{};
        DWORD read = 0;
        if (sessionId == 0xFFFFFFFF)
        {
            const wchar_t* err = L"ERR:no_client_session";
            WritePipeOverlapped(hPipe, err, (DWORD)(wcslen(err) * sizeof(wchar_t)));
        }
        else if (ReadPipeOverlapped(hPipe, buf, sizeof(buf) - sizeof(wchar_t), &read) && read >= sizeof(wchar_t))
        {
            std::wstring mode(buf, read / sizeof(wchar_t));
            while (!mode.empty() && mode.back() == L'\0') mode.pop_back();
            Log(L"Received request from PID=%lu (session %lu), mode=%s", clientPid, sessionId, mode.c_str());
            std::wstring result = RelaunchWithUIAccess(mode, sessionId);
            WritePipeOverlapped(hPipe, result.c_str(), (DWORD)(result.size() * sizeof(wchar_t)));
        }
        else
        {
            Log(L"ReadFile on pipe failed, err=%lu", GetLastError());
        }

        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
    }

    if (hPipe != INVALID_HANDLE_VALUE)
        CloseHandle(hPipe);
    Log(L"Elevator worker loop exiting.");
}

static void WINAPI ServiceCtrlHandler(DWORD ctrl)
{
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN)
    {
        gStatus.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(gStatusHandle, &gStatus);
        if (gStopEvent) SetEvent(gStopEvent);
    }
}

static void WINAPI ServiceMain(DWORD, LPWSTR*)
{
    gStatusHandle = RegisterServiceCtrlHandlerW(kServiceName, ServiceCtrlHandler);
    if (!gStatusHandle) return;

    ZeroMemory(&gStatus, sizeof(gStatus));
    gStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    gStatus.dwCurrentState = SERVICE_START_PENDING;
    gStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(gStatusHandle, &gStatus);

    gStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!gStopEvent)
    {
        gStatus.dwControlsAccepted = 0;
        gStatus.dwCurrentState = SERVICE_STOPPED;
        gStatus.dwWin32ExitCode = GetLastError();
        SetServiceStatus(gStatusHandle, &gStatus);
        return;
    }

    gStatus.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(gStatusHandle, &gStatus);
    Log(L"Service started.");

    ServiceWorkerLoop();

    gStatus.dwControlsAccepted = 0;
    gStatus.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(gStatusHandle, &gStatus);
    CloseHandle(gStopEvent);
    gStopEvent = nullptr;
    Log(L"Service stopped.");
}

int wmain()
{
    SERVICE_TABLE_ENTRYW table[] = {
        { const_cast<LPWSTR>(kServiceName), ServiceMain },
        { nullptr, nullptr }
    };
    if (!StartServiceCtrlDispatcherW(table))
    {
        wprintf(L"This is a Windows Service. Install it via install_privacyhelper.ps1.\n");
        return 1;
    }
    return 0;
}