// 用户态安装/卸载（无 UAC）：
//   install   = 写 HKCU Run 键（登录自启）+ 立即拉起引擎
//   uninstall = 删 Run 键 + 停止引擎 + 尽力清理旧版 SYSTEM 服务
// 导出名沿用 EgInstallService/EgUninstallService/EgEnsureInstalled（CLI 侧免改）
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include "perlucid_ipc.h"
#include "uia_engine.h"

#define EG_RUN_KEY   L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define EG_RUN_VALUE    L"PerlucidEngine"
#define EG_RUN_VALUE_R  L"PerlucidRemote"
#define EG_SERVICE_NAME L"PerlucidSvc"

static std::wstring ExeDir() {
    wchar_t mod[MAX_PATH]; GetModuleFileNameW(NULL, mod, MAX_PATH);
    wchar_t* slash = wcsrchr(mod, L'\\'); if (slash) *slash = 0;
    return mod;
}
static std::wstring EnginePath() { return ExeDir() + L"\\perlucid_engine.exe"; }
// 远控待机项：daemon + 密码都就绪才自启 daemon（待机零绿光，绿光只在被控会话出现）
static std::wstring RemoteDaemonPath() { return ExeDir() + L"\\remote\\perlucid_remote.exe"; }
static std::wstring RemoteAuthPath() { return ExeDir() + L"\\remote\\auth.dat"; }
static bool RemoteReady() {
    return GetFileAttributesW(RemoteDaemonPath().c_str()) != INVALID_FILE_ATTRIBUTES &&
           GetFileAttributesW(RemoteAuthPath().c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool SpawnDaemon() {
    std::wstring exe = RemoteDaemonPath();
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(NULL, &cmd[0], NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool SpawnEngineBg() {
    std::wstring exe = EnginePath();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        EgLog("install: perlucid_engine.exe missing at %s", exe.c_str());
        return false;
    }
    std::wstring cmd = L"\"" + exe + L"\" --bg";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(NULL, &cmd[0], NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi)) {
        EgLog("install: spawn engine failed %lu", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static void KillEngineProcesses() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"perlucid_engine.exe") == 0) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (h) { TerminateProcess(h, 0); CloseHandle(h); }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

// 等待引擎管道就绪
static bool WaitPipeReady(int timeoutMs) {
    for (int t = 0; t < timeoutMs; t += 300) {
        if (WaitNamedPipeW(EG_PIPE_NAME, 200)) return true;
        if (GetLastError() == ERROR_FILE_NOT_FOUND) Sleep(300);
    }
    return false;
}

extern "C" __declspec(dllexport) HRESULT EgInstallService();
extern "C" __declspec(dllexport) HRESULT EgUninstallService();
extern "C" __declspec(dllexport) HRESULT EgEnsureInstalled();

// 用户态安装：写 HKCU Run 键 + 启动待机进程（无 UAC）
// 自启语义：daemon+密码就绪 → 自启远控 daemon（待机无窗无绿光，绿光=被控知情信号）；
//           否则 → 自启引擎（本地自动化常驻，绿光=引擎在跑）
HRESULT EgInstallService() {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, EG_RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL)
        != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(GetLastError());
    bool remoteMode = RemoteReady();
    if (remoteMode) {
        std::wstring cmd = L"\"" + RemoteDaemonPath() + L"\"";
        RegSetValueExW(key, EG_RUN_VALUE_R, 0, REG_SZ,
                       (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        RegDeleteValueW(key, EG_RUN_VALUE); // 引擎不再自启（按需拉起）
        EgLog("install: Run key -> remote daemon (engine on-demand)");
    }
    else {
        if (GetFileAttributesW(EnginePath().c_str()) == INVALID_FILE_ATTRIBUTES) {
            RegCloseKey(key);
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }
        std::wstring cmd = L"\"" + EnginePath() + L"\" --bg";
        RegSetValueExW(key, EG_RUN_VALUE, 0, REG_SZ,
                       (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        RegDeleteValueW(key, EG_RUN_VALUE_R);
        EgLog("install: Run key -> engine");
    }
    RegCloseKey(key);
    // 待机进程未运行则拉起
    if (remoteMode) {
        // daemon 单实例互斥体内判重，直接尝试拉起
        SpawnDaemon();
    }
    else if (!WaitPipeReady(200)) SpawnEngineBg();
    WaitPipeReady(15000);
    EgLog("user-mode install done (HKCU Run key)");
    return S_OK;
}

// 用户态卸载：删两个 Run 值 + 停引擎/daemon + 尽力清旧 SYSTEM 服务（无管理员权限则留给用户）
HRESULT EgUninstallService() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, EG_RUN_KEY, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, EG_RUN_VALUE);
        RegDeleteValueW(key, EG_RUN_VALUE_R);
        RegCloseKey(key);
    }
    KillEngineProcesses();
    // daemon：请求优雅退出（命名事件）
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\PerlucidRemoteExit");
    if (ev) { SetEvent(ev); CloseHandle(ev); }
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, EG_SERVICE_NAME, SERVICE_STOP | DELETE);
        if (svc) {
            SERVICE_STATUS st{};
            ControlService(svc, SERVICE_CONTROL_STOP, &st);
            Sleep(500);
            DeleteService(svc);
            CloseServiceHandle(svc);
            EgLog("legacy SYSTEM service removed");
        }
        CloseServiceHandle(scm);
    }
    return S_OK;
}

// CLI 会话入口：管道不可达时以当前用户拉起引擎（无 UAC）
HRESULT EgEnsureInstalled() {
    if (WaitNamedPipeW(EG_PIPE_NAME, 200)) return S_OK;
    if (!SpawnEngineBg()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    WaitPipeReady(15000);
    return S_OK;
}
