// perlucid_engine.exe：引擎宿主（用户态进程，无 SYSTEM 服务）
// 启动方式：
//   --bg       后台运行管道服务（登录自启 / CLI 自动拉起，无窗口）
//   --watch N  守护子进程：等待 PID N 退出后拉起新引擎（restart 热替换自愈，替代旧 SYSTEM watchdog）
//   --console  前台运行，日志直印控制台（调试用）
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdio.h>
#include <wchar.h>

typedef void (*RunPipeServerFn)(int idleHidden);

static wchar_t g_dir[MAX_PATH] = L"";

static void InitDir() {
    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_dir, L'\\'); if (slash) *slash = 0;
}

static int RunEngine(bool bgIdle) {
    // 正常启动即清除 stop 哨兵（保证之后 perlucid restart 的守护能正常拉起）
    {
        wchar_t sf[MAX_PATH];
        _snwprintf(sf, MAX_PATH - 1, L"%s\\stop.flag", g_dir);
        DeleteFileW(sf);
    }
    // COM：UIA 需要
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    // Per-Monitor DPI 感知：保证 UIA 坐标为物理像素
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef BOOL(WINAPI* SetCtxFn)(HANDLE);
        SetCtxFn f = (SetCtxFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (f) f((HANDLE)-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    }

    wchar_t dllPath[MAX_PATH];
    _snwprintf(dllPath, MAX_PATH - 1, L"%s\\perlucid_core.dll", g_dir);

    HMODULE core = LoadLibraryW(dllPath);
    if (!core) return 2;
    RunPipeServerFn run = (RunPipeServerFn)GetProcAddress(core, "EgRunPipeServer");
    if (!run) return 3;
    run(bgIdle ? 1 : 0); // --bg：overlay 待机隐藏，首条命令唤醒（开机绿光不再出现）
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

// --watch <pid>：等待 pid 退出后拉起新引擎，然后自身退出（轻量守护，不常驻）
static int WatchPid(const wchar_t* pidStr) {
    DWORD pid = (DWORD)_wtoi(pidStr);
    if (pid) {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (h) {
            WaitForSingleObject(h, 10000); // 旧引擎最多等 10s（含自身 ExitProcess 延迟）
            CloseHandle(h);
        }
        else Sleep(400); // 已退出，直接拉起
    }
    wchar_t cmd[MAX_PATH + 16];
    // stop 哨兵：perlucid stop 会先写下此标记再停引擎；若 stop 落在守护等待窗口内，
    // 这里必须放弃拉起，否则引擎会在 stop 之后被复活（僵尸复活漏洞）
    {
        wchar_t sf[MAX_PATH];
        _snwprintf(sf, MAX_PATH - 1, L"%s\\stop.flag", g_dir);
        if (GetFileAttributesW(sf) != INVALID_FILE_ATTRIBUTES) return 0;
    }
    _snwprintf(cmd, MAX_PATH + 15, L"\"%s\\perlucid_engine.exe\" --bg", g_dir);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi))
        return 1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR cmdline, int) {
    // GUI 子系统（构建时 -Wl,--subsystem,windows）：Run 键/自启零黑窗；
    // 终端手动运行时附父控制台恢复输出（--console 调试用）
    if (AttachConsole(ATTACH_PARENT_PROCESS)) freopen("CONOUT$", "w", stdout);
    InitDir();
    if (cmdline && wcsncmp(cmdline, L"--watch ", 8) == 0)
        return WatchPid(cmdline + 8);
    // --bg（登录自启/CLI 自动拉起/远控守护）：overlay 待机隐藏；--console 与无参前台调试：立即显示
    bool bgIdle = cmdline && wcsstr(cmdline, L"--bg") != NULL;
    return RunEngine(bgIdle);
}
