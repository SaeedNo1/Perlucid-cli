// perlucid.exe：CLI 前端
// 用法：
//   perlucid                        进入交互 Shell（提示符 perlucid ~/窗口/子元素>）
//   perlucid <命令>                 单命令执行，本次会话默认 activate ~
//   perlucid help|status|install|uninstall
// 命令语法（与 PowerShell 风格一致，支持引号紧贴如 at"name"）：
//   list windows | list element | list image
//   activate ~ | activate "窗口或元素名"（别名 cd）
//   bringtofront "窗口名"
//   snapshot ["窗口名"]
//   click [left|right] ["元素名"]
//   drag "元素或窗口名" to (x,y)
//   gettext ["元素名"] [from N%] [to M%]（可写 at"name"）
//   getimage "图像名"
//   任意命令前可加 mouse 前缀使用真实光标（平滑移动），默认 UIA 无光标
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "record.h"
#include <tlhelp32.h>
#include <stdio.h>
#include <time.h>
#include <string>
#include <vector>
#include "eg_ipc.h"
#include "eg_remote.h" // 远控 wire 协议（含 winsock2，须在 LEAN_AND_MEAN 下）

// ---------------- 控制台 UTF-16 输入输出 ----------------
static bool g_stdoutIsConsole = true;

static void PrintW(const std::wstring& w) {
    if (g_stdoutIsConsole) {
        DWORD written = 0;
        WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), w.c_str(), (DWORD)w.size(), &written, NULL);
    }
    else {
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
        std::string s(n, 0);
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.data(), (DWORD)s.size(), &written, NULL);
    }
}
static void PrintUtf8(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    PrintW(w);
    PrintW(L"\r\n");
}
static std::wstring ReadLine() {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD read = 0, mode = 0;
    if (GetConsoleMode(h, &mode)) {
        wchar_t buf[4096] = L"";
        ReadConsoleW(h, buf, 4095, &read, NULL);
        std::wstring line(buf, read);
        while (!line.empty() && (line.back() == L'\n' || line.back() == L'\r')) line.pop_back();
        if (!line.empty() && line[0] == 0xFEFF) line.erase(0, 1); // 去 UTF-8 BOM
        return line;
    }
    // 文件/管道输入：行缓冲（ReadFile 可能一次读入多行）
    static std::wstring pending;
    static bool eof = false;
    for (;;) {
        size_t pos = pending.find(L'\n');
        if (pos != std::wstring::npos) {
            std::wstring line = pending.substr(0, pos);
            pending.erase(0, pos + 1);
            while (!line.empty() && line.back() == L'\r') line.pop_back();
            if (!line.empty() && line[0] == 0xFEFF) line.erase(0, 1);
            return line;
        }
        if (eof) {
            if (pending.empty()) return L"\x0001EXIT_EOF";
            std::wstring line = pending; pending.clear();
            while (!line.empty() && line.back() == L'\r') line.pop_back();
            return line;
        }
        char abuf[4096] = "";
        if (!ReadFile(h, abuf, 4095, &read, NULL) || read == 0) { eof = true; continue; }
        int n = MultiByteToWideChar(CP_UTF8, 0, abuf, read, NULL, 0);
        std::wstring w(n, 0);
        if (n > 0) MultiByteToWideChar(CP_UTF8, 0, abuf, read, &w[0], n);
        pending += w;
    }
}

// ---------------- 分词：引号作为硬分隔符（支持 at"name" / from"20%" 紧贴写法） ----------------
static std::vector<std::wstring> Tokenize(const std::wstring& line) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool inQuote = false;
    for (wchar_t c : line) {
        if (c == L'"') {
            if (inQuote || !cur.empty()) { out.push_back(cur); cur.clear(); }
            inQuote = !inQuote;
        }
        else if (c == L' ' || c == L'\t') {
            if (inQuote) cur += c;                    // 引号内的空格保留
            else if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        }
        else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
static std::wstring LowerW(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
static bool ParsePercent(const std::wstring& s, long& v) {
    if (s.empty()) return false;
    wchar_t* end = NULL;
    v = wcstol(s.c_str(), &end, 10);
    return end != s.c_str();
}
static bool ParseXY(const std::wstring& s, long& x, long& y) {
    std::wstring t = s;
    // 去括号
    if (!t.empty() && t.front() == L'(') t = t.substr(1);
    if (!t.empty() && t.back() == L')') t.pop_back();
    size_t comma = t.find(L',');
    if (comma == std::wstring::npos) comma = t.find(L' ');
    if (comma == std::wstring::npos) return false;
    wchar_t* end = NULL;
    x = wcstol(t.c_str(), &end, 10);
    y = wcstol(t.c_str() + comma + 1, &end, 10);
    return true;
}
// 收集 from 起始到行尾/停止词之间的 token，空格拼接（容错：PowerShell 会吞内嵌引号）
static std::wstring JoinTail(const std::vector<std::wstring>& toks, size_t start,
                             const wchar_t* stop1 = NULL, const wchar_t* stop2 = NULL) {
    std::wstring out;
    for (size_t k = start; k < toks.size(); k++) {
        if (stop1 && LowerW(toks[k]) == stop1) break;
        if (stop2 && LowerW(toks[k]) == stop2) break;
        if (!out.empty()) out += L" ";
        out += toks[k];
    }
    return out;
}
static std::string WtoU(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
    std::string s(n, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
    if (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

// ---------------- 管道通信 ----------------
typedef HRESULT (*CoreFn)();
static bool CallCoreExport(const wchar_t* fnName) {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    wchar_t dll[MAX_PATH]; _snwprintf(dll, MAX_PATH - 1, L"%s\\perlucid_core.dll", dir);
    HMODULE core = LoadLibraryW(dll);
    if (!core) return false;
    CoreFn f = (CoreFn)GetProcAddress(core, "EgInstallService");
    if (wcscmp(fnName, L"EgUninstallService") == 0)
        f = (CoreFn)GetProcAddress(core, "EgUninstallService");
    else if (wcscmp(fnName, L"EgEnsureInstalled") == 0)
        f = (CoreFn)GetProcAddress(core, "EgEnsureInstalled");
    if (!f) return false;
    return SUCCEEDED(f());
}

// 以当前用户身份拉起引擎（无 UAC，detached）
static bool g_engineNewlySpawned = false; // 本次进程拉起了引擎 → 需返回 agent 提示词
static bool SpawnEngine() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    std::wstring cmd = std::wstring(L"\"") + dir + L"\\perlucid_engine.exe\" --bg";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(NULL, &cmd[0], NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    g_engineNewlySpawned = true;
    return true;
}

static bool g_autoSpawnEngine = true; // status 命令置 false（只探测不拉起）

// ---------------- 会话锁（防多 agent 抢夺控制权） ----------------
// bin\session.lock 内容："pid lastEpoch"。命令执行期间持锁，退出释放（进程崩溃靠
// TTL 过期 + PID 存活检测自动接管）。全部操作 fail-open：锁自身出问题绝不阻塞工具。
static const long SESSION_TTL_SEC = 180;

static std::wstring SessionLockPath() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    return std::wstring(dir) + L"\\session.lock";
}
// PID 是否为存活的 perlucid.exe 进程（防 PID 复用误判 + 防死进程僵尸锁）
static bool ProcIsPerlucid(DWORD pid) {
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t name[MAX_PATH] = L"";
    DWORD sz = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(h, 0, name, &sz);
    CloseHandle(h);
    if (!ok) return false;
    size_t len = wcslen(name);
    const wchar_t* suffix = L"perlucid.exe";
    size_t sl = wcslen(suffix);
    if (len < sl) return false;
    return _wcsicmp(name + len - sl, suffix) == 0;
}
static bool ReadLockFile(DWORD& pid, __time64_t& lastTs) {
    HANDLE f = CreateFileW(SessionLockPath().c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[128] = "";
    DWORD rd = 0;
    bool ok = ReadFile(f, buf, 127, &rd, NULL) && rd > 0;
    CloseHandle(f);
    if (!ok) return false;
    buf[rd] = 0;
    const char* p = buf;
    if (rd >= 3 && (BYTE)p[0] == 0xEF && (BYTE)p[1] == 0xBB && (BYTE)p[2] == 0xBF) p += 3; // 容忍 UTF-8 BOM
    return (sscanf(p, "%lu %lld", &pid, &lastTs) == 2);
}
static bool WriteLockFile(DWORD pid) {
    HANDLE f = CreateFileW(SessionLockPath().c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[64];
    int n = snprintf(buf, 64, "%lu %lld", (unsigned long)pid, (__int64)time(NULL));
    DWORD wr = 0;
    WriteFile(f, buf, (DWORD)n, &wr, NULL);
    CloseHandle(f);
    return wr == (DWORD)n;
}
static bool TouchSessionLock() { return WriteLockFile(GetCurrentProcessId()); }
static void ReleaseSessionLock() {
    DWORD pid = 0; __time64_t ts = 0;
    if (ReadLockFile(pid, ts) && pid == GetCurrentProcessId())
        DeleteFileW(SessionLockPath().c_str());
}
// 返回 true = 锁到手可以干活；false = 其它会话运行中，outErr 带报错
// fail-open 哲学：锁文件损坏/删不掉/共享冲突一律放行，锁自身绝不能阻塞工具
static bool AcquireSessionLock(std::wstring& outErr) {
    std::wstring lockPath = SessionLockPath();
    for (int attempt = 0; attempt < 4; attempt++) {
        DWORD pid = 0; __time64_t lastTs = 0;
        if (ReadLockFile(pid, lastTs)) {
            __time64_t now = time(NULL);
            bool fresh = (now - lastTs) < SESSION_TTL_SEC;
            bool ownerAlive = (pid != GetCurrentProcessId() && ProcIsPerlucid(pid));
            if (fresh && ownerAlive) {
                wchar_t msg[512];
                _snwprintf(msg, 511,
                    L"[ERROR] Another Perlucid session is running (PID %lu, idle %lld seconds)\r\n"
                    L"Multiple agents controlling at once will fight over windows and focus. Wait for the other session to finish,\r\n"
                    L"or run perlucid unlock to force-release it (the other session's in-progress operations may be interrupted).\r\n"
                    L"The lock auto-expires after being idle for more than %ld seconds; zombie sessions cannot hold it forever.\r\n",
                    (unsigned long)pid, (long long)(now - lastTs), SESSION_TTL_SEC);
                outErr = msg;
                return false;
            }
            // 过期 / 死进程 / 是自己 → 接管（覆盖写入）
            WriteLockFile(GetCurrentProcessId());
            return true; // 写失败也放行（fail-open）
        }
        // 读不到：文件不存在，或内容损坏
        HANDLE f = CreateFileW(lockPath.c_str(), GENERIC_WRITE,
                               FILE_SHARE_READ, NULL, CREATE_NEW, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            char buf[64];
            int n = snprintf(buf, 64, "%lu %lld", (unsigned long)GetCurrentProcessId(), (__int64)time(NULL));
            DWORD wr = 0;
            WriteFile(f, buf, (DWORD)n, &wr, NULL);
            CloseHandle(f);
            return true;
        }
        DWORD e = GetLastError();
        if (e == ERROR_FILE_EXISTS) {
            // 文件在但读不出 → 损坏：删除重建；删不掉则放行（绝不阻塞工具）
            if (attempt < 2) { DeleteFileW(lockPath.c_str()); Sleep(30); continue; }
            return true;
        }
        return true; // 共享冲突等其它错误 → 放行
    }
    outErr = L"[ERROR] Session lock contention failed (multiple sessions started at once), please retry\r\n";
    return false;
}

// 初次唤起引擎时返回 agent 须知（bin\perlucid-agent.md）
// 打印频率：每次工具生命周期只打一次（标记文件记录），perlucid stop 关闭工具时删标记，下次启动重新打
static std::wstring AgentIntroFlagPath() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    return std::wstring(dir) + L"\\agent_intro.flag";
}
static void ClearAgentIntroFlag() {
    DeleteFileW(AgentIntroFlagPath().c_str());
}
static void PrintAgentIntro() {
    std::wstring flag = AgentIntroFlagPath();
    if (GetFileAttributesW(flag.c_str()) != INVALID_FILE_ATTRIBUTES) return; // 本次生命周期已打印过
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    wchar_t path[MAX_PATH]; _snwprintf(path, MAX_PATH - 1, L"%s\\perlucid-agent.md", dir);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0) { CloseHandle(f); return; }
    std::vector<char> buf(sz);
    DWORD rd = 0;
    if (ReadFile(f, buf.data(), sz, &rd, NULL) && rd) {
        const char* p = buf.data();
        DWORD n = rd;
        if (n >= 3 && (BYTE)p[0] == 0xEF && (BYTE)p[1] == 0xBB && (BYTE)p[2] == 0xBF) { p += 3; n -= 3; } // 去 BOM
        PrintW(L"\r\n========== Perlucid Agent Notice (first response after tool startup) ==========\r\n");
        PrintUtf8(std::string(p, n));
        PrintW(L"======================================================\r\n\r\n");
        // 写标记（stop 时删除，下次启动重新打印）
        HANDLE ff = CreateFileW(flag.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (ff != INVALID_HANDLE_VALUE) CloseHandle(ff);
    }
    CloseHandle(f);
}

// ---------------- 远控传输层（g_remoteSock 非空时，SendRequest 走 TCP 而非命名管道）----------------
// 设计：远控模式复用全部既有命令解析（ParseAndRun），只是把"发给本机引擎管道"换成
// "发给被控端远控守护进程"，命令分类/审计/告示全在被控端完成，本端零额外敏感行为。
static SOCKET g_remoteSock = INVALID_SOCKET;

static void WsaOnce() {
    static bool done = false;
    if (done) return;
    WSADATA d{};
    WSAStartup(MAKEWORD(2, 2), &d);
    done = true;
}

static bool RemoteSendOnce(const EgRequest& req, std::string& resp, bool& ok) {
    if (!EgFrameSend(g_remoteSock, &req, sizeof(req))) {
        PrintW(L"[ERROR] Remote control connection lost\r\n");
        return false;
    }
    std::vector<char> frame;
    if (!EgFrameRecv(g_remoteSock, frame, 8u << 20)) {
        PrintW(L"[ERROR] Remote control connection lost\r\n");
        return false;
    }
    ok = !frame.empty() && frame[0] == '\x02';
    resp.assign(frame.begin() + 1, frame.end());
    return true;
}

// CDP 本地直调的远控替代：把 fnName+参数映射回引擎 EG_CMD_CDP* 管道命令（在被控端执行）
static bool CdpRemoteTransmit(const char* fnName, const char* a, const char* b, std::string& out) {
    EgRequest req{};
    req.magic = EG_REQ_MAGIC;
    strncpy(req.path, "~", sizeof(req.path) - 1);
    if (strcmp(fnName, "EgCdpCall") == 0) {           // a=url匹配 b=js代码
        strncpy(req.cmd, EG_CMD_CDP, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.extra, b, sizeof(req.extra) - 1);
    }
    else if (strcmp(fnName, "EgCdpFileCall") == 0) {  // a=js文件 b=url匹配
        strncpy(req.cmd, EG_CMD_CDPF, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.arg2, b, sizeof(req.arg2) - 1);
    }
    else if (strcmp(fnName, "EgCdpShotCall") == 0) {  // a=保存路径 b=url匹配
        strncpy(req.cmd, EG_CMD_CDPSHOT, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.arg2, b, sizeof(req.arg2) - 1);
    }
    else if (strcmp(fnName, "EgCdpClickCall") == 0) { // a=选择器|x,y b=url匹配
        strncpy(req.cmd, EG_CMD_CDPCLICK, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.arg2, b, sizeof(req.arg2) - 1);
    }
    else if (strcmp(fnName, "EgCdpFindCall") == 0) {
        strncpy(req.cmd, EG_CMD_CDPFIND, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.arg2, b, sizeof(req.arg2) - 1);
    }
    else if (strcmp(fnName, "EgCdpTextCall") == 0) {
        strncpy(req.cmd, EG_CMD_CDPTEXT, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
        strncpy(req.arg2, b, sizeof(req.arg2) - 1);
    }
    else if (strcmp(fnName, "EgCdpTabsCall") == 0) {
        strncpy(req.cmd, EG_CMD_CDPTABS, 23);
    }
    else if (strcmp(fnName, "EgCdpActivateCall") == 0) {
        strncpy(req.cmd, EG_CMD_CDPACT, 23);
        strncpy(req.arg1, a, sizeof(req.arg1) - 1);
    }
    else { PrintW(L"[ERROR] Remote control mode does not support this CDP export\r\n"); return false; }
    bool ok = false;
    if (!RemoteSendOnce(req, out, ok)) return false;
    return ok;
}

static bool TrySendOnce(const EgRequest& req, std::string& resp, bool& ok,
                        int maxAttempts, DWORD delayMs) {
    // 多次重试，容忍引擎处理间隙的管道重建竞态
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        HANDLE pipe = CreateFileW(EG_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) {
            DWORD e = GetLastError();
            if (e == ERROR_PIPE_BUSY) { WaitNamedPipeW(EG_PIPE_NAME, 3000); continue; }
            Sleep(delayMs);
            continue;
        }
        DWORD wr = 0;
        if (!WriteFile(pipe, &req, sizeof(req), &wr, NULL)) { CloseHandle(pipe); return false; }
        EgRespHdr hdr{};
        DWORD rd = 0;
        if (!ReadFile(pipe, &hdr, sizeof(hdr), &rd, NULL) || hdr.magic != EG_RSP_MAGIC) { CloseHandle(pipe); return false; }
        resp.resize(hdr.len);
        if (hdr.len && !ReadFile(pipe, &resp[0], hdr.len, &rd, NULL)) { CloseHandle(pipe); return false; }
        ok = hdr.ok != 0;
        CloseHandle(pipe);
        return true;
    }
    return false;
}

static bool SendRequest(const EgRequest& req, std::string& resp, bool& ok) {
    // 远控模式：请求经 TCP 发往被控端守护进程（分类/审计/告示在被控端完成）
    if (g_remoteSock != INVALID_SOCKET) return RemoteSendOnce(req, resp, ok);
    if (TrySendOnce(req, resp, ok, 8, 150)) return true;
    // 引擎不可达：自动以当前用户拉起（无 UAC）后重试一轮
    if (!g_autoSpawnEngine) return false;
    g_autoSpawnEngine = false;
    if (!SpawnEngine()) return false;
    return TrySendOnce(req, resp, ok, 30, 300); // 引擎初始化（COM/UIA）需时，最多等 ~9s
}

// ---------------- CDP 本地直调（浏览器属用户会话，不走 SYSTEM 服务网络） ----------------
typedef int (__cdecl *CdpFn2)(const char*, const char*, char*, int);
static bool CdpLocal(const char* fnName, const char* a, const char* b, std::string& out) {
    // 远控模式：CDP 在被控端引擎执行（映射回 EG_CMD_CDP* 管道命令）
    if (g_remoteSock != INVALID_SOCKET) return CdpRemoteTransmit(fnName, a, b, out);
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    wchar_t dll[MAX_PATH]; _snwprintf(dll, MAX_PATH - 1, L"%s\\perlucid_core.dll", dir);
    HMODULE core = LoadLibraryW(dll);
    if (!core) { PrintW(L"[ERROR] Failed to load perlucid_core.dll\r\n"); return false; }
    CdpFn2 f = (CdpFn2)GetProcAddress(core, fnName);
    if (!f) { PrintW(L"[ERROR] CDP export function not found\r\n"); FreeLibrary(core); return false; }
    char buf[65536] = "";
    int ok = f(a, b, buf, sizeof(buf));
    out = buf;
    FreeLibrary(core);
    return ok != 0;
}

static bool SendSimple(const char* cmd, const char* arg1, const char* arg2,
                       long x = 0, long y = 0, long a = 0, long b = 0, bool mouse = false,
                       const std::string& path = "~", std::string* out = nullptr, bool* ok = nullptr,
                       bool json = false) {
    EgRequest req{};
    req.magic = EG_REQ_MAGIC;
    req.mouse = mouse ? 1 : 0;
    req.json = json ? 1 : 0;
    strncpy(req.cmd, cmd, sizeof(req.cmd) - 1);
    strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
    if (arg1) strncpy(req.arg1, arg1, sizeof(req.arg1) - 1);
    if (arg2) strncpy(req.arg2, arg2, sizeof(req.arg2) - 1);
    req.x = x; req.y = y; req.a = a; req.b = b;
    std::string resp; bool rok = false;
    if (!SendRequest(req, resp, rok)) {
        PrintW(L"[ERROR] Cannot connect to the Perlucid engine (auto-spawn failed)\r\n");
        PrintW(L"TIP: Run `perlucid install` to configure login autostart, or run perlucid_engine.exe --console manually to debug\r\n");
        return false;
    }
    PrintUtf8(resp);
    if (out) *out = resp;
    if (ok) *ok = rok;
    return rok;
}

// ---------------- PATH 管理 ----------------
static void AddDirToUserPath() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    wchar_t val[4096] = L""; DWORD size = sizeof(val), type = 0;
    RegQueryValueExW(key, L"Path", NULL, &type, (BYTE*)val, &size);
    std::wstring cur = val;
    // 已包含则跳过
    if (cur.find(dir) != std::wstring::npos) { RegCloseKey(key); return; }
    std::wstring nv = cur.empty() ? dir : (cur.back() == L';' ? cur + dir : cur + L";" + dir);
    RegSetValueExW(key, L"Path", 0, REG_EXPAND_SZ, (const BYTE*)nv.c_str(), (DWORD)((nv.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    // 广播环境变量变更，使新开的 cmd/PowerShell 立即可用
    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 2000, &res);
    PrintW(L"[OK] Perlucid directory added to the user PATH environment variable (takes effect in newly opened terminals)\r\n");
}
static void RemoveDirFromUserPath() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    wchar_t val[4096] = L""; DWORD size = sizeof(val), type = 0;
    RegQueryValueExW(key, L"Path", NULL, &type, (BYTE*)val, &size);
    std::wstring cur = val;
    size_t pos = cur.find(std::wstring(L";") + dir);
    if (pos == std::wstring::npos) {
        if (cur.compare(0, wcslen(dir), dir) == 0) pos = 0, cur.erase(0, wcslen(dir) + (cur.size() > wcslen(dir) ? 1 : 0));
        RegCloseKey(key); return;
    }
    cur.erase(pos, wcslen(dir) + 1);
    RegSetValueExW(key, L"Path", 0, REG_EXPAND_SZ, (const BYTE*)cur.c_str(), (DWORD)((cur.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 2000, &res);
    PrintW(L"[OK] Perlucid directory removed from the user PATH\r\n");
}

// ---------------- 顶层管理命令 ----------------
// ---------------- 远控命令族（set password / remote list|serve|<ip>）----------------
// 知情同意设计：所有敏感行为（认证/分类/审计/告示/结束控制按钮）都在被控端可见，
// 控制端只做"连上去、发命令、打印结果"，本端不隐藏任何东西。
static bool ParseAndRun(const std::wstring& line, const std::string& path, std::string* activateName);

static std::wstring RemoteU8ToW(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ---- set password 纯 CLI 交互：控制台读行（真实控制台隐藏回显；管道重定向则普通读行）----
static std::wstring CliReadLine(const wchar_t* prompt, bool hide) {
    PrintW(prompt);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(in, &mode)) {
        if (hide) SetConsoleMode(in, (mode & ~ENABLE_ECHO_INPUT) | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT);
        wchar_t w[257] = L""; DWORD rd = 0;
        bool ok = ReadConsoleW(in, w, 256, &rd, NULL) != 0;
        if (hide) SetConsoleMode(in, mode);
        PrintW(L"\r\n");
        if (!ok) return L"";
        w[rd] = 0;
        std::wstring s(w);
        while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n')) s.pop_back();
        return s;
    }
    // 重定向 stdin：按字节读行
    std::string line;
    char c = 0; DWORD rd = 0;
    while (ReadFile(in, &c, 1, &rd, NULL) && rd == 1 && c != '\n') {
        if (c != '\r') line.push_back(c);
        if (line.size() >= 200) break;
    }
    PrintW(L"\r\n");
    return RemoteU8ToW(line);
}

// 读 auth.dat（"salthex:Hhex"）用于改密码时验证当前密码
static bool CliReadAuth(const std::wstring& authPath, std::vector<BYTE>& salt, std::vector<BYTE>& hash) {
    HANDLE f = CreateFileW(authPath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[256] = ""; DWORD rd = 0;
    bool ok = ReadFile(f, buf, 255, &rd, NULL) && rd > 0;
    CloseHandle(f);
    if (!ok) return false;
    buf[rd] = 0;
    char* colon = strchr(buf, ':');
    if (!colon) return false;
    *colon = 0;
    std::vector<BYTE> hs;
    if (!EgHexDecode(buf, salt) || !EgHexDecode(colon + 1, hs)) return false;
    hash = hs;
    return salt.size() == 16 && hash.size() == 32;
}

// ---- perlucid set password "****"（纯 CLI：改密码验证当前密码 + 重输确认，不弹任何窗口）----
static int CmdSetPassword(const wchar_t* pwd) {
    std::wstring pw = pwd ? pwd : L"";
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    std::wstring remoteDir = std::wstring(dir) + L"\\remote";
    CreateDirectoryW(remoteDir.c_str(), NULL);
    std::wstring authPath = remoteDir + L"\\auth.dat";
    // 改密码场景：先验证当前密码（防本机他人悄悄改掉远控密码架空"结束控制"机制）
    std::vector<BYTE> oldSalt, oldHash;
    bool hasOld = CliReadAuth(authPath, oldSalt, oldHash);
    if (hasOld) {
        std::wstring old = CliReadLine(L"Enter current password (verification required to change): ", true);
        std::string oldU = WtoU(old);
        std::vector<BYTE> cat(oldU.begin(), oldU.end());
        cat.insert(cat.end(), oldSalt.begin(), oldSalt.end());
        BYTE h[32];
        EgSha256(cat.data(), cat.size(), h);
        if (EgHexEncode(h, 32) != EgHexEncode(oldHash.data(), 32)) {
            PrintW(L"[ERROR] Current password is incorrect, not changed\r\n");
            return 1;
        }
    }
    if (pw.empty()) pw = CliReadLine(L"Enter new password: ", true);
    if (pw.empty()) { PrintW(L"[ERROR] No new password entered\r\n"); return 1; }
    if (pw.size() > 128) { PrintW(L"[ERROR] Password too long (max 128 characters)\r\n"); return 1; }
    // 重输确认（纯 CLI，隐藏回显），不一致抛错
    std::wstring again = CliReadLine(L"Re-enter new password: ", true);
    if (again.empty()) { PrintW(L"[ERROR] Confirmation input not completed, password not changed\r\n"); return 1; }
    if (again != pw) { PrintW(L"[ERROR] The two entries do not match, password not changed\r\n"); return 1; }
    // 写 bin\remote\auth.dat：salt(16B随机) + H = SHA256(utf8密码 || salt)，不存明文
    BYTE salt[16], hash[32];
    HCRYPTPROV hp = 0;
    if (!CryptAcquireContextW(&hp, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
        !CryptGenRandom(hp, 16, salt)) {
        PrintW(L"[ERROR] Random number generation failed\r\n");
        return 1;
    }
    CryptReleaseContext(hp, 0);
    std::string pwdU = WtoU(pw);
    std::vector<BYTE> cat(pwdU.begin(), pwdU.end());
    cat.insert(cat.end(), salt, salt + 16);
    if (!EgSha256(cat.data(), cat.size(), hash)) { PrintW(L"[ERROR] SHA-256 computation failed\r\n"); return 1; }
    std::string line = EgHexEncode(salt, 16) + ":" + EgHexEncode(hash, 32);
    HANDLE f = CreateFileW(authPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { PrintW(L"[ERROR] Failed to write auth.dat\r\n"); return 1; }
    DWORD wr = 0;
    WriteFile(f, line.data(), (DWORD)line.size(), &wr, NULL);
    CloseHandle(f);
    PrintW(L"[OK] Remote control password set (bin\\remote\\auth.dat, only salt+hash stored, never plaintext; takes effect immediately for the running daemon)\r\n");
    PrintW(L"TIP: Run perlucid remote serve [--lan] [--shell] to start the daemon\r\n");
    return 0;
}

// ---- perlucid remote list：收 UDP beacon（2.5s），列内网已开启远控的主机 ----
static int CmdRemoteList() {
    WsaOnce();
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == INVALID_SOCKET) { PrintW(L"[ERROR] Failed to create UDP socket\r\n"); return 1; }
    BOOL reuse = TRUE;
    setsockopt(udp, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(EG_REMOTE_UDP_PORT);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(udp, (sockaddr*)&addr, sizeof(addr)) != 0) {
        PrintW(L"[ERROR] Failed to bind UDP 3778\r\n");
        closesocket(udp);
        return 1;
    }
    PrintW(L"Discovering Perlucid remote control hosts on the LAN (6s, covering one beacon cycle)...\r\n\r\n");
    PrintW(L"IP address         Hostname            TCP port Password shell\r\n");
    PrintW(L"-----------------------------------------------------------------\r\n");
    char buf[512];
    int found = 0;
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 6000) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(udp, &rs);
        timeval tv{ 0, 300000 }; // 300ms 分片轮询，总窗口 2.5s
        if (select(0, &rs, NULL, NULL, &tv) <= 0) continue;
        sockaddr_in from{}; int flen = sizeof(from);
        int r = recvfrom(udp, buf, 511, 0, (sockaddr*)&from, &flen);
        if (r <= 0) continue;
        buf[r] = 0;
        if (strncmp(buf, EG_REMOTE_BANNER "|", strlen(EG_REMOTE_BANNER) + 1) != 0) continue;
        char ip[64] = "";
        InetNtopA(AF_INET, &from.sin_addr, ip, 63);
        // 按 IP 去重（同一主机 5s 一次 beacon）
        struct BeaconSeen { char ip[64]; };
        static BeaconSeen seen[64];
        static int seenN = 0;
        bool dup = false;
        for (int i = 0; i < seenN; i++)
            if (strcmp(seen[i].ip, ip) == 0) { dup = true; break; }
        if (dup) continue;
        if (seenN < 64) { strncpy(seen[seenN].ip, ip, 63); seenN++; }
        // 解析: banner|host|port|pw=x|shell=y
        char* p = buf + strlen(EG_REMOTE_BANNER) + 1;
        char* host = p; char* q = strchr(p, '|'); if (!q) continue; *q = 0; p = q + 1;
        char* port = p; q = strchr(p, '|'); if (!q) continue; *q = 0; p = q + 1;
        bool pw = strstr(p, "pw=1") != NULL;
        bool sh = strstr(p, "shell=1") != NULL;
        int hn = MultiByteToWideChar(CP_UTF8, 0, host, -1, NULL, 0);
        std::wstring hostW(hn, 0);
        if (hn > 0) MultiByteToWideChar(CP_UTF8, 0, host, -1, &hostW[0], hn);
        int in = MultiByteToWideChar(CP_UTF8, 0, ip, -1, NULL, 0);
        std::wstring ipW(in, 0);
        if (in > 0) MultiByteToWideChar(CP_UTF8, 0, ip, -1, &ipW[0], in);
        int pn = MultiByteToWideChar(CP_UTF8, 0, port, -1, NULL, 0);
        std::wstring portW(pn, 0);
        if (pn > 0) MultiByteToWideChar(CP_UTF8, 0, port, -1, &portW[0], pn);
        wchar_t row[640];
        _snwprintf(row, 639, L"%-18s %-19s %-8s %-6s %s\r\n",
                   ipW.c_str(), hostW.c_str(), portW.c_str(), pw ? L"set" : L"none", sh ? L"on" : L"off");
        PrintW(row);
        found++;
    }
    if (!found) PrintW(L"(No hosts found - the controlled machine needs to run perlucid remote serve --lan)\r\n");
    else PrintW(L"\r\nConnect example: perlucid remote <IP> tree --password \"****\"\r\n");
    closesocket(udp);
    return 0;
}

// ---- perlucid remote serve [--lan] [--shell]：拉起常驻守护进程 ----
static int CmdRemoteServe(const std::vector<std::wstring>& opts) {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    std::wstring exe = std::wstring(dir) + L"\\remote\\perlucid_remote.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        PrintW(L"[ERROR] bin\\remote\\perlucid_remote.exe not found (run build.bat first)\r\n");
        return 1;
    }
    // 已在运行检测（互斥体）
    HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\PerlucidRemoteMutex");
    if (m) {
        CloseHandle(m);
        PrintW(L"[TIP] Remote control daemon is already running\r\n");
        return 0;
    }
    std::wstring cmd = L"\"" + exe + L"\"";
    for (auto& o : opts) { cmd += L" "; cmd += o; }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(NULL, &cmd[0], NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi)) {
        PrintW(L"[ERROR] Failed to start daemon\r\n");
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    PrintW(L"[OK] Remote control daemon started (bin\\remote\\perlucid_remote.exe)\r\n");
    PrintW(L"Visible on the controlled machine: engine green glow + a red \"End Control\" button window per session + audit.log auditing\r\n");
    return 0;
}

// ---- TCP 握手 + 认证（挑战-响应：T = SHA256(H||nonce)，H = SHA256(pwd||salt)）----
static bool RemoteConnect(const wchar_t* hostPort, const wchar_t* pwdW, const char* mode, std::wstring& err) {
    WsaOnce();
    std::wstring hp = hostPort;
    WORD port = EG_REMOTE_TCP_PORT_DEFAULT;
    size_t colon = hp.rfind(L':');
    if (colon != std::wstring::npos && hp.find(L"//") == std::wstring::npos) {
        port = (WORD)_wtoi(hp.c_str() + colon + 1);
        hp = hp.substr(0, colon);
    }
    std::string host = WtoU(hp);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { err = L"socket creation failed"; return false; }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (InetPtonA(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        // 主机名解析（beacon 里的主机名可直接用）
        ADDRINFOA hints{};
        hints.ai_family = AF_INET;
        ADDRINFOA* res = NULL;
        if (getaddrinfo(host.c_str(), NULL, &hints, &res) != 0 || !res) {
            closesocket(s);
            err = L"Cannot resolve host: " + hp;
            return false;
        }
        a.sin_addr = ((sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    if (connect(s, (sockaddr*)&a, sizeof(a)) != 0) {
        closesocket(s);
        err = L"Connection failed " + hp + L":" + std::to_wstring(port);
        return false;
    }
    // 1) 收挑战 banner + salt + nonce
    std::vector<char> ch;
    if (!EgFrameRecv(s, ch, 4096)) { closesocket(s); err = L"Handshake receive failed"; return false; }
    std::string challenge(ch.data(), ch.size());
    if (challenge.rfind(EG_REMOTE_BANNER " ", 0) != 0) {
        closesocket(s);
        err = L"Peer is not an Perlucid remote control service";
        return false;
    }
    size_t sp1 = challenge.find(' '), sp2 = challenge.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        closesocket(s); err = L"Invalid handshake format"; return false;
    }
    std::vector<BYTE> salt, nonce;
    if (!EgHexDecode(challenge.substr(sp1 + 1, sp2 - sp1 - 1), salt) ||
        !EgHexDecode(challenge.substr(sp2 + 1), nonce)) {
        closesocket(s); err = L"Invalid handshake format"; return false;
    }
    // 2) 计算 T = SHA256(H || nonce)，H = SHA256(utf8密码 || salt)
    std::string pwd = WtoU(pwdW);
    std::vector<BYTE> cat(pwd.begin(), pwd.end());
    cat.insert(cat.end(), salt.begin(), salt.end());
    BYTE H[32], T[32];
    EgSha256(cat.data(), cat.size(), H);
    std::vector<BYTE> cat2(H, H + 32);
    cat2.insert(cat2.end(), nonce.begin(), nonce.end());
    EgSha256(cat2.data(), cat2.size(), T);
    EgFrameSendText(s, EgHexEncode(T, 32));
    // 3) 会话模式
    EgFrameSendText(s, mode);
    std::vector<char> resp;
    if (!EgFrameRecv(s, resp, 4096)) { closesocket(s); err = L"Failed to receive authentication response"; return false; }
    std::string r(resp.data(), resp.size());
    if (r.rfind("OK", 0) != 0) {
        closesocket(s);
        err = RemoteU8ToW(r.rfind("ERR ", 0) == 0 ? r.substr(4) : r);
        return false;
    }
    g_remoteSock = s;
    return true;
}

// ---- perlucid remote <ip[:端口]> <命令...> [--password "****"] ----
static int CmdRemoteExec(const std::vector<std::wstring>& toks) {
    // 提取 --password
    std::wstring pwd;
    std::vector<std::wstring> rest;
    for (size_t k = 0; k < toks.size(); k++) {
        if (LowerW(toks[k]) == L"--password") {
            if (k + 1 >= toks.size()) { PrintW(L"[ERROR] --password must be followed by a password\r\n"); return 1; }
            pwd = toks[++k];
        }
        else rest.push_back(toks[k]);
    }
    if (rest.empty() || pwd.empty()) {
        PrintW(L"[ERROR] Usage: perlucid remote <ip[:port]> <command...> --password \"****\"\r\n"
               L"        perlucid remote list\r\n"
               L"        perlucid remote serve [--lan] [--shell]\r\n"
               L"        perlucid remote <ip> shell \"command\"   (requires the controlled machine's daemon started with --shell)\r\n");
        return 1;
    }
    bool shellMode = false;
    std::vector<std::wstring> cmdToks(rest.begin() + 1, rest.end());
    if (!cmdToks.empty() && LowerW(cmdToks[0]) == L"shell") { shellMode = true; cmdToks.erase(cmdToks.begin()); }
    std::wstring cmdline;
    for (auto& t : cmdToks) {
        if (!cmdline.empty()) cmdline += L" ";
        if (t.find(L' ') != std::wstring::npos) { cmdline += L"\""; cmdline += t; cmdline += L"\""; }
        else cmdline += t;
    }
    if (shellMode && cmdline.empty()) {
        PrintW(L"[ERROR] Usage: perlucid remote <ip> shell \"command\"\r\n");
        return 1;
    }
    std::wstring err;
    if (!RemoteConnect(rest[0].c_str(), pwd.c_str(), shellMode ? "shell" : "auto", err)) {
        PrintW(L"[ERROR] " + err + L"\r\n");
        return 1;
    }
    int rc = 0;
    if (shellMode) {
        // 单条 shell 命令：帧发送 → 收结果
        if (!EgFrameSendText(g_remoteSock, WtoU(cmdline))) {
            PrintW(L"[ERROR] Remote control connection lost\r\n");
            rc = 1;
        }
        else {
            std::vector<char> frame;
            if (!EgFrameRecv(g_remoteSock, frame, 8u << 20)) {
                PrintW(L"[ERROR] Remote control connection lost\r\n");
                rc = 1;
            }
            else {
                bool ok = !frame.empty() && frame[0] == '\x02';
                std::string out(frame.begin() + 1, frame.end());
                PrintUtf8(out);
                rc = ok ? 0 : 1;
            }
        }
    }
    else {
        // auto 模式：复用全部既有命令解析（SendRequest 自动切换为远控传输）
        bool runOk = ParseAndRun(cmdline, "~", nullptr);
        rc = runOk ? 0 : 1;
    }
    closesocket(g_remoteSock);
    g_remoteSock = INVALID_SOCKET;
    return rc;
}

static void ShowHelp() {
    PrintW(
        L"Perlucid-cli - turns the GUI into a CLI so agents can drive the interface via cmd/PowerShell\r\n"
        L"\r\n"
        L"Usage: perlucid [command]   (with no command, enters the interactive shell, prompt perlucid ~/path>)\r\n"
        L"\r\n"
        L"Command list:\r\n"
        L"  list windows                     List all open windows\r\n"
        L"  activate \"window or element name\"  Switch the operation target (like cd); activate ~ returns to the desktop root\r\n"
        L"  bringtofront \"window name\"        Bring the window to the front\r\n"
        L"  snapshot [\"window name\"]          Screenshot the window, outputs a PNG path\r\n"
        L"  list element                     List all child elements of the current context\r\n"
        L"  click [left|right] [\"element name\"]  Click an element (UIA Invoke by default, no cursor)\r\n"
        L"  drag \"element or window name\" to (x,y)  Drag the element to a screen coordinate\r\n"
        L"  gettext [\"element name\"] [from N%] [to M%]   Get a text fragment\r\n"
        L"  list image                       List all images in the window\r\n"
        L"  getimage \"image name\"            View an image, outputs a PNG path\r\n"
        L"  send \"text\" wait(sec) \"text2\"     Keyboard input goes to the session-active window (unaffected by human window switching)\r\n"
        L"      Inside quotes: [Ctrl] [Alt] [Win] [Shift] (held down) [Enter] [Tab] [Esc] [Del]\r\n"
        L"        [BS] [Up/Down/Left/Right] [F1]-[F12], \\n newline, \\t Tab\r\n"
        L"      Example: send \"[Win]\" wait(0.1) \"r\"   send \"TASKKILL /F /IM a.exe\\n\"\r\n"
        L"  wait(sec)                         Standalone wait, e.g. wait(2)\r\n"
        L"  waitfor \"name\" [sec]              Poll until a window/element appears (default 10s, prints the path when found)\r\n"
        L"  find \"name\"                      Deep-search elements across all top-level windows, prints \"window/path | type | rect\"\r\n"
        L"  winmove \"window name\" (x,y)       Move a window (two-argument x y form also supported)\r\n"
        L"  winresize \"window name\" (w,h)     Resize a window\r\n"
        L"  winmin \"window name\" / winrestore \"window name\"   Minimize / restore a window\r\n"
        L"  setvalue \"element name\" \"content\"  Write element text directly (UIA ValuePattern, no keyboard focus needed)\r\n"
        L"  Append --json to a command        windows/children/tree output JSON structure\r\n"
        L"\r\n"
        L"  mouse prefix: prepend mouse to any interactive command to use the real cursor (0.5s smooth ease-in-out movement)\r\n"
        L"    Example: mouse click left \"OK\"   mouse drag \"icon\" to (800,600)\r\n"
        L"\r\n"
        L"Management commands:\r\n"
        L"  install / uninstall / status / help\r\n"
        L"  stop                               Shut down the engine (the green glow and virtual cursor fade away with it)\r\n"
        L"  unlock                             Force-release the session lock (escape hatch)\r\n"
        L"  telluser \"markdown\"               Show information to the user in a message window (# heading / - list / **bold** / `code`, \\n newline)\r\n"
        L"\r\n"
        L"LAN remote control (informed-consent design: the controlled machine always sees the green glow/notice and can one-click \"End Control\"):\r\n"
        L"  set password \"****\"               Set/change the remote control password (pure CLI: changing verifies the current password first, then re-entry with hidden echo; a mismatch reports an error)\r\n"
        L"  remote list                       Discover hosts on the LAN with remote control enabled (6s, UDP beacon)\r\n"
        L"  remote serve [--lan] [--shell]    Start the local remote control daemon (by default only 127.0.0.1 may connect)\r\n"
        L"  remote <ip[:port]> <command...>    After password authentication, forwards commands to the controlled machine's engine for execution\r\n"
        L"      [--password \"****\"]           Example: remote 192.168.1.5 tree --password \"abc\"\r\n"
        L"  remote <ip> shell \"command\"        Run a cmd command on the controlled machine (daemon must be started with --shell)\r\n"
        L"                                    (all three levels - observe/control/shell - require the password)\r\n"
        L"\r\n"
        L"Desktop recording:\r\n"
        L"  record [--seconds N] [--fps F]    Record the window event stream (appear/vanish/move/resize/title/icon/foreground switch)\r\n"
        L"      [--outdir DIR]                + synchronized screen recording frames (PNG), timeline-aligned; output at bin\\records\\rec_*\r\n"
        L"                                    (events.log + manifest.txt + frames\\; ends on Ctrl+C or window close)\r\n"
        L"\r\n"
        L"Session lock: only one session may control at a time (prevents multiple agents fighting); the lock is held\r\n"
        L"  while a command runs; hitting the lock returns an error; an idle lock auto-expires after 180s; stop/unlock releases it immediately.\r\n"
        L"\r\n"
        L"Mod system (.plmod):\r\n"
        L"  loadmod \"path\"                    Validate and install a mod (syntax/conflict failures raise an error)\r\n"
        L"  unloadmod \"mod name\"              Uninstall a mod\r\n"
        L"  list mods                         List installed mods and their macro signatures\r\n"
        L"  Mod macros can be used directly as commands ($params expand automatically); same-named macros are called with a namespace:\r\n"
        L"    qq sendmsg \"Zhang San\" \"Hello\"    or bare name    sendmsg \"Zhang San\" \"Hello\"\r\n"
        L"\r\n"
        L"Supports QT/WIN32/WPF/Electron and any framework exposing UIA. Cursorless operation by default.\r\n");
}
static int CmdStatus() {
    // 登录自启配置（HKCU Run 键）
    bool autoStart = false;
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        DWORD type = 0, size = 0;
        autoStart = (RegQueryValueExW(key, L"PerlucidEngine", NULL, &type, NULL, &size) == ERROR_SUCCESS);
        RegCloseKey(key);
    }
    PrintW(autoStart ? L"Autostart: configured (HKCU Run key)\r\n" : L"Autostart: not configured (run perlucid install to configure)\r\n");
    // 旧版 SYSTEM 服务残留检查
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SERVICE_QUERY_STATUS);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, L"PerlucidSvc", SERVICE_QUERY_STATUS);
        if (svc) {
            SERVICE_STATUS st{};
            QueryServiceStatus(svc, &st);
            const wchar_t* s = (st.dwCurrentState == SERVICE_RUNNING) ? L"running" : L"stopped";
            PrintW((std::wstring(L"Legacy SYSTEM service: still present (") + s + L", recommend running sc delete PerlucidSvc as administrator)\r\n").c_str());
            CloseServiceHandle(svc);
        }
        else PrintW(L"Legacy SYSTEM service: none\r\n");
        CloseServiceHandle(scm);
    }
    // 引擎探测（status 只探测，不自动拉起）
    g_autoSpawnEngine = false;
    std::string resp; bool ok = false;
    EgRequest req{}; req.magic = EG_REQ_MAGIC; strncpy(req.cmd, "ping", 8); strncpy(req.path, "~", 8);
    if (SendRequest(req, resp, ok)) {
        wchar_t line[256];
        MultiByteToWideChar(CP_UTF8, 0, resp.c_str(), -1, line, 255);
        PrintW((std::wstring(L"Engine: online (") + line + L")\r\n").c_str());
        return 0;
    }
    PrintW(L"Engine: offline\r\n");
    return 1;
}

// ---------------- 命令解析 + 执行 ----------------
struct ParsedCmd {
    bool valid = false;
    bool mouse = false;
    bool json = false;
    char cmd[24] = "";
    std::string arg1, arg2;
    long x = 0, y = 0, a = 0, b = 0;
};

static bool ExecuteParsed(const ParsedCmd& p, const std::string& path) {
    if (!SendSimple(p.cmd, p.arg1.c_str(), p.arg2.c_str(), p.x, p.y, p.a, p.b, p.mouse, path,
                    nullptr, nullptr, p.json))
        return false;
    return true;
}

static bool ParseAndRun(const std::wstring& line, const std::string& path, std::string* activateName);

// ---------------- 模组系统（.plmod：Perlucid Mod） ----------------
// 模组 = 文本文件，首行 #perlucid-mod，@name/@author/@version/@desc/@macro 指令，
// @macro 体内逐行写 perlucid 命令，$参数 在执行时展开为带引号的实参。
// 安装目录 = exe 同级 mods\；loadmod 校验通过后复制进去，运行时自动扫描加载。
struct EgMacro {
    std::wstring name;
    std::vector<std::wstring> params;   // 不含 $ 前缀
    std::vector<std::wstring> body;     // 命令行（原始文本）
    int line = 0;                       // @macro 所在行（报错用）
};
struct EgMod {
    std::wstring name, author, version, desc;
    std::vector<EgMacro> macros;
};

static std::wstring ModsDir() {
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    return std::wstring(dir) + L"\\mods";
}
static std::wstring TrimW(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}
static void ReplaceAllW(std::wstring& s, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::wstring::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}
static bool ReadTextFileUtf8(const std::wstring& path, std::wstring& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == INVALID_FILE_SIZE || sz > 4 * 1024 * 1024) { CloseHandle(f); return false; }
    std::vector<char> buf(sz + 1);
    DWORD rd = 0;
    if (!ReadFile(f, buf.data(), sz, &rd, NULL)) { CloseHandle(f); return false; }
    CloseHandle(f);
    const char* p = buf.data();
    int n = (int)rd;
    if (n >= 3 && (BYTE)p[0] == 0xEF && (BYTE)p[1] == 0xBB && (BYTE)p[2] == 0xBF) { p += 3; n -= 3; } // 去 BOM
    int wn = MultiByteToWideChar(CP_UTF8, 0, p, n, NULL, 0);
    out.resize(wn);
    if (wn > 0) MultiByteToWideChar(CP_UTF8, 0, p, n, &out[0], wn);
    return true;
}
static bool ValidModName(const std::wstring& n) {
    if (n.empty() || n.size() > 48) return false;
    for (wchar_t c : n) if (!iswalnum((wint_t)c) && c != L'_' && c != L'-') return false;
    return true;
}
// 内置命令名（模组宏不得与它们冲突，避免遮蔽核心命令）
static const wchar_t* const g_builtinCmds[] = {
    L"list", L"activate", L"cd", L"bringtofront", L"waitfor", L"find", L"snapshot", L"tree",
    L"move", L"scroll", L"js", L"cdp", L"cdpf", L"cdpshot", L"cdpclick", L"cdpdrag", L"cdptype",
    L"cdpfind", L"cdptext", L"cdptabs", L"cdpactivate", L"click", L"dragat", L"drag",
    L"gettext", L"getimage", L"send", L"sendpost", L"wait", L"clip", L"setvalue", L"setval",
    L"telluser", L"stop", L"shutdown", L"off", L"restart", L"unlock", L"loadmod", L"unloadmod",
    L"help", L"?", L"status", L"install", L"uninstall", L"exit", L"quit", L"q", L"mouse",
    L"winmove", L"winresize", L"winmin", L"winrestore", L"mods"
};
static bool IsBuiltinCmd(const std::wstring& n) {
    for (auto* b : g_builtinCmds) if (_wcsicmp(b, n.c_str()) == 0) return true;
    return false;
}

// 解析 .plmod 文本；返回错误信息（空串 = 成功），错误带行号
static std::wstring ParseModText(const std::wstring& text, EgMod& mod) {
    std::vector<std::wstring> lines;
    {
        std::wstring cur;
        for (wchar_t c : text) {
            if (c == L'\n') { lines.push_back(cur); cur.clear(); }
            else cur += c;
        }
        lines.push_back(cur);
    }
    auto isBlank = [&](const std::wstring& s) { return s.find_first_not_of(L" \t\r\n") == std::wstring::npos; };
    size_t k = 0;
    while (k < lines.size() && isBlank(lines[k])) k++;
    if (k >= lines.size()) return L"File is empty";
    if (TrimW(lines[k]) != L"#perlucid-mod")
        return L"Line " + std::to_wstring(k + 1) + L": the first line must be the #perlucid-mod header";
    k++;
    EgMacro cur;
    bool inMacro = false;
    auto flush = [&]() -> std::wstring {
        if (inMacro) {
            if (cur.body.empty()) return L"Line " + std::to_wstring(cur.line) + L": macro '" + cur.name + L"' has an empty body";
            mod.macros.push_back(cur);
            inMacro = false;
        }
        return L"";
    };
    for (; k < lines.size(); k++) {
        std::wstring t = TrimW(lines[k]);
        if (t.empty()) continue;
        if (t[0] == L'#') continue; // 注释
        if (t[0] == L'@') {
            std::vector<std::wstring> toks = Tokenize(t.substr(1));
            if (toks.empty()) return L"Line " + std::to_wstring(k + 1) + L": empty directive";
            std::wstring d = LowerW(toks[0]);
            std::wstring err = flush();
            if (!err.empty()) return err;
            if (d == L"macro") {
                if (toks.size() < 2) return L"Line " + std::to_wstring(k + 1) + L": @macro is missing a macro name";
                cur = EgMacro();
                cur.name = toks[1];
                cur.line = (int)(k + 1);
                for (size_t p = 2; p < toks.size(); p++) {
                    if (toks[p][0] != L'$' || toks[p].size() < 2)
                        return L"Line " + std::to_wstring(k + 1) + L": parameter '" + toks[p] + L"' must start with $";
                    cur.params.push_back(toks[p].substr(1));
                }
                if (IsBuiltinCmd(cur.name))
                    return L"Line " + std::to_wstring(k + 1) + L": macro name '" + cur.name + L"' conflicts with a built-in command";
                if (!ValidModName(cur.name))
                    return L"Line " + std::to_wstring(k + 1) + L": macro name '" + cur.name + L"' contains invalid characters";
                inMacro = true;
            }
            else if (d == L"name" || d == L"author" || d == L"version" || d == L"desc") {
                std::wstring val = JoinTail(toks, 1);
                if (val.empty()) return L"Line " + std::to_wstring(k + 1) + L": @" + d + L" is missing a value";
                if (d == L"name") {
                    if (ValidModName(val)) mod.name = val;
                    else return L"Line " + std::to_wstring(k + 1) + L": @name '" + val + L"' contains invalid characters (letters/digits/_/- only, max 48 characters)";
                }
                else if (d == L"author") mod.author = val;
                else if (d == L"version") mod.version = val;
                else mod.desc = val;
            }
            else return L"Line " + std::to_wstring(k + 1) + L": unknown directive @" + toks[0] + L" (supported: name/author/version/desc/macro)";
        }
        else {
            if (!inMacro) return L"Line " + std::to_wstring(k + 1) + L": command lines must be inside an @macro block";
            cur.body.push_back(t);
        }
    }
    std::wstring err = flush();
    if (!err.empty()) return err;
    if (mod.name.empty()) return L"Missing @name directive";
    if (mod.macros.empty()) return L"The mod defines no @macro";
    return L"";
}

// 扫描 mods\*.plmod 与 mods\<子文件夹>\*.plmod 全部已安装模组（单个损坏只跳过并警告，不影响其它）
// 模组统一放在 exe 同级 mods\ 目录，每模组一个文件夹（源码 + README + egm/dll）
static void LoadInstalledMods(std::vector<EgMod>& out, std::vector<std::wstring>* warnings = nullptr) {
    std::wstring dir = ModsDir();
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*.plmod").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.push_back(dir + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // 子文件夹
    WIN32_FIND_DATAW dd{};
    HANDLE hd = FindFirstFileW((dir + L"\\*").c_str(), &dd);
    if (hd != INVALID_HANDLE_VALUE) {
        do {
            if (!(dd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(dd.cFileName, L".") == 0 || wcscmp(dd.cFileName, L"..") == 0) continue;
            std::wstring sub = dir + L"\\" + dd.cFileName;
            HANDLE hs = FindFirstFileW((sub + L"\\*.plmod").c_str(), &fd);
            if (hs == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.push_back(sub + L"\\" + fd.cFileName);
            } while (FindNextFileW(hs, &fd));
            FindClose(hs);
        } while (FindNextFileW(hd, &dd));
        FindClose(hd);
    }
    for (auto& path : files) {
        EgMod mod;
        std::wstring text;
        if (!ReadTextFileUtf8(path, text)) {
            if (warnings) warnings->push_back(std::wstring(L"Read failed: ") + path);
            continue;
        }
        std::wstring err = ParseModText(text, mod);
        if (!err.empty()) {
            if (warnings) warnings->push_back(path + L": " + err);
            continue;
        }
        out.push_back(mod);
    }
}

static int DoListMods() {
    std::vector<std::wstring> warns;
    std::vector<EgMod> mods;
    LoadInstalledMods(mods, &warns);
    for (auto& w : warns) PrintW((std::wstring(L"[WARN] Skipping broken mod ") + w + L"\r\n").c_str());
    if (mods.empty()) { PrintW(L"(No mods installed; use loadmod \"path\" to install)\r\n"); return 1; }
    wchar_t buf[64];
    for (size_t i = 0; i < mods.size(); i++) {
        _snwprintf(buf, 63, L"[%d] %s %s", (int)(i + 1), mods[i].name.c_str(),
                   mods[i].version.empty() ? L"" : (L"v" + mods[i].version).c_str());
        PrintW(buf);
        if (!mods[i].author.empty()) PrintW(L"  by " + mods[i].author);
        PrintW(L"\r\n");
        if (!mods[i].desc.empty()) PrintW(L"    " + mods[i].desc + L"\r\n");
        for (auto& m : mods[i].macros) {
            std::wstring sig = L"    " + m.name;
            for (auto& p : m.params) sig += L" $" + p;
            PrintW(sig + L"\r\n");
        }
    }
    return 0;
}

static int DoLoadMod(const std::wstring& rawPath) {
    std::wstring path = TrimW(rawPath);
    while (!path.empty() && (path.front() == L'"' || path.front() == L'\'')) path.erase(0, 1);
    while (!path.empty() && (path.back() == L'"' || path.back() == L'\'')) path.pop_back();
    if (path.empty()) { PrintW(L"[ERROR] Usage: loadmod \"mod file path\"\r\n"); return 1; }
    std::wstring text;
    if (!ReadTextFileUtf8(path, text)) {
        PrintW(L"[ERROR] loadmod failed: cannot read file '" + path + L"'\r\n"); return 1;
    }
    EgMod mod;
    std::wstring err = ParseModText(text, mod);
    if (!err.empty()) { PrintW(L"[ERROR] loadmod failed: " + err + L"\r\n"); return 1; }
    // 宏与已安装其它模组的冲突提示（同名宏先装者优先）
    {
        std::vector<EgMod> installed;
        LoadInstalledMods(installed);
        std::wstring dup;
        for (auto& im : installed) {
            if (im.name == mod.name) dup += L"a mod with the same name will be overwritten ";
            for (auto& m : im.macros)
                for (auto& nm : mod.macros)
                    if (_wcsicmp(m.name.c_str(), nm.name.c_str()) == 0 && im.name != mod.name)
                        PrintW(L"[WARN] Macro '" + nm.name + L"' conflicts with installed mod '" + im.name + L"' (first installed wins)\r\n");
        }
        if (!dup.empty()) PrintW(L"[WARN] " + dup + L"\r\n");
    }
    std::wstring dir = ModsDir();
    CreateDirectoryW(dir.c_str(), NULL);
    std::wstring dst = dir + L"\\" + mod.name + L".plmod";
    if (!CopyFileW(path.c_str(), dst.c_str(), FALSE)) {
        PrintW(L"[ERROR] loadmod failed: failed to write to the mods directory (" + dst + L")\r\n"); return 1;
    }
    std::wstring macros;
    for (size_t i = 0; i < mod.macros.size(); i++) {
        if (i) macros += L", ";
        macros += mod.macros[i].name;
    }
    PrintW(L"[OK] Mod '" + mod.name + L"' loaded (" + std::to_wstring(mod.macros.size()) + L" macros: " + macros + L")\r\n");
    PrintW(L"     Installed at: " + dst + L"\r\n");
    return 0;
}

static int DoUnloadMod(const std::wstring& rawName) {
    std::wstring name = TrimW(rawName);
    if (!ValidModName(name)) { PrintW(L"[ERROR] Usage: unloadmod \"mod name\"\r\n"); return 1; }
    std::wstring dst = ModsDir() + L"\\" + name + L".plmod";
    if (DeleteFileW(dst.c_str())) { PrintW(L"[OK] Mod '" + name + L"' uninstalled\r\n"); return 0; }
    PrintW(L"[ERROR] Installed mod '" + name + L"' not found\r\n"); return 1;
}

static int g_macroDepth = 0;
static bool RunMacro(const EgMod& mod, const EgMacro& m, const std::vector<std::wstring>& args,
                     const std::string& path) {
    if (g_macroDepth >= 5) { PrintW(L"[ERROR] Macro nesting too deep (possible recursion), aborting\r\n"); return false; }
    if (args.size() < m.params.size()) {
        std::wstring need;
        for (auto& p : m.params) need += L"$" + p + L" ";
        PrintW(L"[ERROR] Macro '" + m.name + L"' requires " + std::to_wstring(m.params.size()) +
               L" arguments: " + need + L"\r\n");
        return false;
    }
    g_macroDepth++;
    PrintW(L"[mod:" + mod.name + L"] Running macro '" + m.name + L"' (" + std::to_wstring(m.body.size()) + L" steps)\r\n");
    bool ok = true;
    for (size_t s = 0; s < m.body.size(); s++) {
        std::wstring line = m.body[s];
        for (size_t p = 0; p < m.params.size(); p++)
            ReplaceAllW(line, L"$" + m.params[p], L"\"" + args[p] + L"\"");
        for (int d = 1; d <= 9 && d <= (int)args.size(); d++) {
            wchar_t pos[8]; _snwprintf(pos, 7, L"$%d", d);
            ReplaceAllW(line, pos, L"\"" + args[d - 1] + L"\"");
        }
        PrintW(L"  > " + line + L"\r\n");
        if (!ParseAndRun(line, path, nullptr)) {
            PrintW(L"[ERROR] Macro '" + m.name + L"' failed at step " + std::to_wstring(s + 1) + L", aborting\r\n");
            ok = false;
            break;
        }
    }
    g_macroDepth--;
    if (ok) PrintW(L"[OK] Macro '" + m.name + L"' completed\r\n");
    return ok;
}

// ---------------- 引擎停止（优先管道优雅退出：绿光/光标渐隐；失败 taskkill 兜底） ----------------
static int DoStop() {
    // stop 哨兵：pending 的 --watch 守护在拉起引擎前检查此标记，存在则放弃拉起
    // （否则 stop 若落在 restart 守护等待窗口内，引擎会被守护复活——僵尸复活漏洞）
    {
        wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
        wchar_t flag[MAX_PATH]; _snwprintf(flag, MAX_PATH - 1, L"%s\\stop.flag", dir);
        HANDLE f = CreateFileW(flag, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    }
    EgRequest req{};
    req.magic = EG_REQ_MAGIC;
    strncpy(req.cmd, EG_CMD_STOP, sizeof(req.cmd) - 1);
    strncpy(req.path, "~", sizeof(req.path) - 1);
    std::string resp; bool ok = false;
    if (TrySendOnce(req, resp, ok, 3, 150)) {  // 不自动拉起（status 同款只探测）
        PrintUtf8(resp);
        ClearAgentIntroFlag(); // 工具关闭：清除须知标记，下次启动重新打印
        DeleteFileW(SessionLockPath().c_str()); // 工具关闭：释放会话锁
        return 0;
    }
    int killed = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"perlucid_engine.exe") == 0) {
                    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (h) { TerminateProcess(h, 0); CloseHandle(h); killed++; }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    if (killed) PrintW(L"[OK] Engine shut down (green glow and virtual cursor are gone)\r\n");
    else PrintW(L"[INFO] Engine is not running\r\n");
    ClearAgentIntroFlag(); // 工具关闭：清除须知标记
    DeleteFileW(SessionLockPath().c_str()); // 工具关闭：释放会话锁
    return 0;
}

static bool ParseAndRun(const std::wstring& line, const std::string& path, std::string* activateName = nullptr) {
    std::vector<std::wstring> toks = Tokenize(line);
    if (toks.empty()) return true;
    // --json 全局开关：从 token 中剥离（避免被当作命令参数）
    bool jsonFlag = false;
    for (size_t k = 0; k < toks.size();) {
        if (LowerW(toks[k]) == L"--json") { jsonFlag = true; toks.erase(toks.begin() + k); }
        else k++;
    }
    size_t i = 0;
    ParsedCmd p;
    p.json = jsonFlag;
    if (LowerW(toks[0]) == L"mouse" && toks.size() > 1) { p.mouse = true; i = 1; }
    if (i >= toks.size()) return true;
    std::wstring c0 = LowerW(toks[i]);
    auto next = [&]() -> std::wstring { return (i + 1 < toks.size()) ? toks[++i] : L""; };

    if (c0 == L"help" || c0 == L"?") { ShowHelp(); return true; }
    if (c0 == L"list") {
        std::wstring what = next();
        std::wstring w = LowerW(what);
        if (w == L"windows" || w == L"window") strncpy(p.cmd, EG_CMD_WINDOWS, 23);
        else if (w == L"element" || w == L"elements") {
            strncpy(p.cmd, EG_CMD_CHILDREN, 23);
            std::wstring tgt = JoinTail(toks, i + 1);
            if (!tgt.empty()) p.arg1 = WtoU(tgt); // list element "窗口名" 单命令直达
        }
        else if (w == L"image" || w == L"images") strncpy(p.cmd, EG_CMD_IMAGES, 23);
        else if (w == L"mods") {
            int rc = DoListMods();
            // DLL 模组（引擎侧加载）
            EgRequest req{};
            req.magic = EG_REQ_MAGIC;
            strncpy(req.cmd, EG_CMD_MODLIST, 23);
            std::string resp; bool ok = false;
            if (SendRequest(req, resp, ok) && !resp.empty()) {
                PrintW(L"--- DLL mods ---\r\n");
                PrintUtf8(resp);
            }
            return true;
        }
        else { PrintW(L"[ERROR] list target: windows / element / image / mods\r\n"); return false; }
        p.valid = true;
    }
    else if (c0 == L"activate" || c0 == L"cd") {
        std::wstring target = JoinTail(toks, i + 1);
        if (target.empty() || target == L"~") {
            if (activateName) *activateName = "~";
            return true;
        }
        std::string name = WtoU(target);
        if (activateName) { *activateName = name; return true; }  // 预留：调用方自行维护路径
        bool ok = SendSimple(EG_CMD_ACTIVATE, name.c_str(), NULL, 0, 0, 0, 0, false, path);
        return ok;
    }
    else if (c0 == L"bringtofront") {
        std::wstring target = JoinTail(toks, i + 1);
        if (target.empty()) { PrintW(L"[ERROR] Usage: bringtofront \"window name\"\r\n"); return false; }
        p.arg1 = WtoU(target);
        strncpy(p.cmd, EG_CMD_FRONT, 23);
        p.valid = true;
    }
    else if (c0 == L"waitfor") {
        // waitfor "名" [秒] —— 轮询等待窗口/元素出现（默认 10s）
        std::wstring name = next();
        if (name.empty()) { PrintW(L"[ERROR] Usage: waitfor \"name\" [sec]\r\n"); return false; }
        long secs = 10;
        if (i + 1 < toks.size()) {
            wchar_t* e = nullptr;
            long v = wcstol(toks[i + 1].c_str(), &e, 10);
            if (e && *e == 0 && v > 0) { secs = v; i++; }
        }
        p.arg1 = WtoU(name);
        p.a = secs * 1000;
        strncpy(p.cmd, EG_CMD_WAITFOR, 23);
        p.valid = true;
    }
    else if (c0 == L"find") {
        // find "名" —— 跨全部顶层窗口深搜元素（多 token 空格分隔 = AND 匹配）
        std::wstring name = JoinTail(toks, i + 1);
        if (name.empty()) { PrintW(L"[ERROR] Usage: find \"name\"\r\n"); return false; }
        p.arg1 = WtoU(name);
        strncpy(p.cmd, EG_CMD_FIND, 23);
        p.valid = true;
    }
    else if (c0 == L"winmove") {
        // winmove "窗口名" (x,y) 或 winmove "窗口名" x y
        std::wstring name = next();
        if (name.empty()) { PrintW(L"[ERROR] Usage: winmove \"window name\" (x,y)\r\n"); return false; }
        long x = 0, y = 0;
        bool got = false;
        if (i + 1 < toks.size() && toks[i + 1].find(L'(') != std::wstring::npos) {
            got = ParseXY(toks[i + 1], x, y); i++;
        }
        else if (i + 2 < toks.size()) {
            x = _wtol(toks[i + 1].c_str()); y = _wtol(toks[i + 2].c_str());
            got = true; i += 2;
        }
        if (!got) { PrintW(L"[ERROR] Usage: winmove \"window name\" (x,y)\r\n"); return false; }
        p.arg1 = WtoU(name);
        p.x = x; p.y = y;
        strncpy(p.cmd, EG_CMD_WINMOVE, 23);
        p.valid = true;
    }
    else if (c0 == L"winresize") {
        // winresize "窗口名" (w,h) 或 winresize "窗口名" w h
        std::wstring name = next();
        if (name.empty()) { PrintW(L"[ERROR] Usage: winresize \"window name\" (w,h)\r\n"); return false; }
        long w = 0, hh = 0;
        bool got = false;
        if (i + 1 < toks.size() && toks[i + 1].find(L'(') != std::wstring::npos) {
            got = ParseXY(toks[i + 1], w, hh); i++;
        }
        else if (i + 2 < toks.size()) {
            w = _wtol(toks[i + 1].c_str()); hh = _wtol(toks[i + 2].c_str());
            got = true; i += 2;
        }
        if (!got) { PrintW(L"[ERROR] Usage: winresize \"window name\" (w,h)\r\n"); return false; }
        p.arg1 = WtoU(name);
        p.a = w; p.b = hh;
        strncpy(p.cmd, EG_CMD_WINRESIZE, 23);
        p.valid = true;
    }
    else if (c0 == L"winmin") {
        std::wstring name = JoinTail(toks, i + 1);
        if (name.empty()) { PrintW(L"[ERROR] Usage: winmin \"window name\"\r\n"); return false; }
        p.arg1 = WtoU(name);
        strncpy(p.cmd, EG_CMD_WINMIN, 23);
        p.valid = true;
    }
    else if (c0 == L"winrestore") {
        std::wstring name = JoinTail(toks, i + 1);
        if (name.empty()) { PrintW(L"[ERROR] Usage: winrestore \"window name\"\r\n"); return false; }
        p.arg1 = WtoU(name);
        strncpy(p.cmd, EG_CMD_WINRESTORE, 23);
        p.valid = true;
    }
    else if (c0 == L"snapshot") {
        std::wstring tail = JoinTail(toks, i + 1);
        bool b64 = (LowerW(tail).find(L"--b64") != std::wstring::npos);
        if (!b64) {
            if (!tail.empty()) p.arg1 = WtoU(tail);
            strncpy(p.cmd, EG_CMD_SNAP, 23);
            p.valid = true;
        }
        else {
            // snapshot --b64 [窗口名]：截屏后直接输出 base64（agent 即取即用）
            std::wstring target = tail;
            size_t pos = LowerW(target).find(L"--b64");
            if (pos != std::wstring::npos)
                target = target.substr(0, pos) + target.substr(pos + 5);
            while (!target.empty() && (target[0] == L' ' || target[0] == L'"')) target.erase(0, 1);
            while (!target.empty() && (target.back() == L' ' || target.back() == L'"')) target.pop_back();
            std::string resp; bool ok = false;
            EgRequest req{}; req.magic = EG_REQ_MAGIC;
            strncpy(req.cmd, EG_CMD_SNAP, 23);
            strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
            if (!target.empty()) {
                int m = WideCharToMultiByte(CP_UTF8, 0, target.c_str(), -1, NULL, 0, NULL, NULL);
                std::string u(m, 0); WideCharToMultiByte(CP_UTF8, 0, target.c_str(), -1, &u[0], m, NULL, NULL);
                if (!u.empty() && u.back() == '\0') u.pop_back();
                strncpy(req.arg1, u.c_str(), sizeof(req.arg1) - 1);
            }
            if (!SendRequest(req, resp, ok)) { PrintW(L"[ERROR] Engine connection failed\r\n"); return false; }
            if (!ok) { PrintUtf8(resp); return false; }
            // resp = PNG 绝对路径 → 读文件 → base64
            int m2 = MultiByteToWideChar(CP_UTF8, 0, resp.c_str(), (int)resp.size(), NULL, 0);
            std::wstring wfile(m2, 0);
            MultiByteToWideChar(CP_UTF8, 0, resp.c_str(), (int)resp.size(), &wfile[0], m2);
            HANDLE f = CreateFileW(wfile.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            if (f == INVALID_HANDLE_VALUE) { PrintW(L"[ERROR] Failed to open the screenshot\r\n"); return false; }
            DWORD sz = GetFileSize(f, NULL);
            std::vector<BYTE> buf(sz);
            DWORD rd = 0; ReadFile(f, buf.data(), sz, &rd, NULL); CloseHandle(f);
            static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve((sz + 2) / 3 * 4);
            for (DWORD k = 0; k < sz; k += 3) {
                DWORD v = (DWORD)buf[k] << 16 | (k + 1 < sz ? (DWORD)buf[k + 1] << 8 : 0) | (k + 2 < sz ? buf[k + 2] : 0);
                out += B64[(v >> 18) & 63]; out += B64[(v >> 12) & 63];
                out += (k + 1 < sz) ? B64[(v >> 6) & 63] : '=';
                out += (k + 2 < sz) ? B64[v & 63] : '=';
            }
            PrintW(L"data:image/png;base64,\r\n");
            PrintUtf8(out);
            PrintW(L"\r\n");
            return true;
        }
    }
    else if (c0 == L"tree") {
        strncpy(p.cmd, EG_CMD_TREE, 23);
        std::wstring tgt = JoinTail(toks, i + 1);
        if (!tgt.empty()) p.arg1 = WtoU(tgt); // tree "窗口名" 单命令直达
        p.valid = true;
    }
    else if (c0 == L"move") {
        // mouse move to (x,y) —— 悬停移动不点击（滚轮悬停、焦点探测）
        if (i + 2 < toks.size() && LowerW(toks[i + 1]) == L"to" && toks[i + 2].find(L'(') != std::wstring::npos) {
            std::wstring coord = toks[i + 2];
            size_t lp = coord.find(L'('), cp = coord.find(L')'), cm = coord.find(L',');
            if (lp == std::wstring::npos || cp == std::wstring::npos || cm == std::wstring::npos) {
                PrintW(L"[ERROR] Usage: mouse move to (x,y)\r\n"); return false;
            }
            p.x = _wtol(coord.substr(lp + 1, cm - lp - 1).c_str());
            p.y = _wtol(coord.substr(cm + 1, cp - cm - 1).c_str());
            strncpy(p.cmd, EG_CMD_MOVE, 23);
            p.valid = true;
        }
        else { PrintW(L"[ERROR] Usage: mouse move to (x,y)\r\n"); return false; }
    }
    else if (c0 == L"scroll") {
        // scroll ["元素名"] (up|down) [行数]；mouse 前缀支持真实滚轮
        size_t j = i + 1;
        std::vector<std::wstring> parts;
        std::wstring dir;
        long n = 3;
        while (j < toks.size()) {
            if (LowerW(toks[j]) == L"up" || LowerW(toks[j]) == L"down") { dir = LowerW(toks[j]); j++; break; }
            parts.push_back(toks[j]); j++;
        }
        if (dir.empty()) { PrintW(L"[ERROR] Usage: scroll [\"element name\"] (up|down) [lines]\r\n"); return false; }
        if (j < toks.size()) { wchar_t* e = nullptr; long v = wcstol(toks[j].c_str(), &e, 10); if (e && *e == 0 && v > 0) n = v; }
        std::wstring name = JoinTail(parts, 0);
        if (!name.empty()) p.arg1 = WtoU(name);
        p.arg2 = WtoU(dir);
        p.a = n;
        strncpy(p.cmd, EG_CMD_SCROLL, 23);
        p.valid = true;
    }
    else if (c0 == L"js") {
        std::wstring code = JoinTail(toks, i + 1);
        if (code.empty()) { PrintW(L"[ERROR] Usage: js \"javascript code\" (the session path must be inside a browser window)\r\n"); return false; }
        std::string resp; bool ok = false;
        EgRequest req{}; req.magic = EG_REQ_MAGIC;
        strncpy(req.cmd, EG_CMD_JS, 23);
        strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
        {
            int m = WideCharToMultiByte(CP_UTF8, 0, code.c_str(), -1, NULL, 0, NULL, NULL);
            std::string u(m, 0); WideCharToMultiByte(CP_UTF8, 0, code.c_str(), -1, &u[0], m, NULL, NULL);
            if (!u.empty() && u.back() == '\0') u.pop_back();
            strncpy(req.extra, u.c_str(), sizeof(req.extra) - 1);
        }
        if (!SendRequest(req, resp, ok)) { PrintW(L"[ERROR] Engine connection failed\r\n"); return false; }
        PrintUtf8(resp);
        return ok;
    }
    else if (c0 == L"cdp") {
        // cdp [url匹配子串] "js代码" —— CDP 虚拟执行（不抢前台/无焦点要求）
        std::vector<std::wstring> rest(toks.begin() + i + 1, toks.end());
        std::wstring match, code;
        if (!rest.empty()) {
            // 最后一段（或唯一段）视为代码；若两段则第一段是 url 匹配
            // 代码里通常含空格/括号，被 Tokenize 保序；直接拼接判断
            if (rest.size() >= 2) {
                match = rest[0];
                for (size_t k = 1; k < rest.size(); k++) { if (k > 1) code += L" "; code += rest[k]; }
            }
            else code = rest[0];
        }
        if (code.empty()) { PrintW(L"[ERROR] Usage: cdp [url match substring] \"js code\"\r\n"); return false; }
        std::string out;
        bool ok = CdpLocal("EgCdpCall", WtoU(match).c_str(), WtoU(code).c_str(), out);
        PrintUtf8(out);
        return ok;
    }
    else if (c0 == L"cdpf") {
        // cdpf "js文件路径" [url匹配子串] —— 大段 JS 从文件注入（无长度限制）
        std::vector<std::wstring> rest(toks.begin() + i + 1, toks.end());
        if (rest.empty()) { PrintW(L"[ERROR] Usage: cdpf \"js file path\" [url match substring]\r\n"); return false; }
        std::wstring file = rest[0];
        std::wstring match = JoinTail(rest, 1);
        std::string out;
        bool ok = CdpLocal("EgCdpFileCall", WtoU(file).c_str(), WtoU(match).c_str(), out);
        PrintUtf8(out);
        return ok;
    }
    else if (c0 == L"cdpshot") {
        // cdpshot "保存路径.png" [url匹配子串] —— CDP 虚拟截图
        std::vector<std::wstring> rest(toks.begin() + i + 1, toks.end());
        if (rest.empty()) { PrintW(L"[ERROR] Usage: cdpshot \"save path.png\" [url match substring]\r\n"); return false; }
        std::wstring match = JoinTail(rest, 1);
        std::string out;
        bool ok = CdpLocal("EgCdpShotCall", WtoU(rest[0]).c_str(), WtoU(match).c_str(), out);
        PrintUtf8(out);
        return ok;
    }
    else if (c0 == L"cdpclick" || c0 == L"cdpfind" || c0 == L"cdptext") {
        // cdpclick "css选择器|x,y" [url匹配] / cdpfind "选择器" [url匹配] / cdptext ["选择器"] [url匹配]
        std::vector<std::wstring> rest(toks.begin() + i + 1, toks.end());
        if (rest.empty()) {
            if (c0 == L"cdpclick") PrintW(L"[ERROR] Usage: cdpclick \"css selector|x,y\" [url match substring]\r\n");
            else if (c0 == L"cdpfind") PrintW(L"[ERROR] Usage: cdpfind \"css selector\" [url match substring]\r\n");
            else PrintW(L"[ERROR] Usage: cdptext [\"css selector\"] [url match substring]\r\n");
            return false;
        }
        const char* fn = c0 == L"cdpclick" ? "EgCdpClickCall" : (c0 == L"cdpfind" ? "EgCdpFindCall" : "EgCdpTextCall");
        std::wstring match = JoinTail(rest, 1);
        std::string out;
        bool ok = CdpLocal(fn, WtoU(rest[0]).c_str(), WtoU(match).c_str(), out);
        PrintUtf8(out);
        return ok;
    }
    else if (c0 == L"cdpdrag" || c0 == L"cdptype") {
        // cdpdrag "起点" "终点" [url匹配] / cdptype "文本" ["选择器"] [url匹配] —— 三参 CDP 导出
        std::vector<std::wstring> rest(toks.begin() + i + 1, toks.end());
        if (rest.size() < 2) {
            if (c0 == L"cdpdrag") PrintW(L"[ERROR] Usage: cdpdrag \"css selector|x,y\" \"css selector|x,y\" [url match substring]\r\n");
            else PrintW(L"[ERROR] Usage: cdptype \"text\" [\"css selector\"] [url match substring]\r\n");
            return false;
        }
        std::string ra = WtoU(rest[0]);
        std::string rb = WtoU(rest[1]);
        std::string rc = rest.size() >= 3 ? WtoU(JoinTail(rest, 2)) : "";
        if (g_remoteSock != INVALID_SOCKET) {
            // 远控：三参 CDP 走引擎管道命令（cdpdrag: arg1=起点 arg2=终点 extra=url匹配；
            // cdptype: extra=文本 arg1=选择器 arg2=url匹配）
            EgRequest req{};
            req.magic = EG_REQ_MAGIC;
            strncpy(req.path, "~", sizeof(req.path) - 1);
            if (c0 == L"cdpdrag") {
                strncpy(req.cmd, EG_CMD_CDPDRAG, 23);
                strncpy(req.arg1, ra.c_str(), sizeof(req.arg1) - 1);
                strncpy(req.arg2, rb.c_str(), sizeof(req.arg2) - 1);
                strncpy(req.extra, rc.c_str(), sizeof(req.extra) - 1);
            }
            else {
                strncpy(req.cmd, EG_CMD_CDPTYPE, 23);
                strncpy(req.extra, ra.c_str(), sizeof(req.extra) - 1);
                strncpy(req.arg1, rb.c_str(), sizeof(req.arg1) - 1);
                strncpy(req.arg2, rc.c_str(), sizeof(req.arg2) - 1);
            }
            std::string out; bool ok = false;
            ok = RemoteSendOnce(req, out, ok);
            PrintUtf8(out);
            return ok;
        }
        wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
        wchar_t dll[MAX_PATH]; _snwprintf(dll, MAX_PATH - 1, L"%s\\perlucid_core.dll", dir);
        HMODULE core = LoadLibraryW(dll);
        if (!core) { PrintW(L"[ERROR] Failed to load perlucid_core.dll\r\n"); return false; }
        typedef int (__cdecl *CdpFn3)(const char*, const char*, const char*, char*, int);
        CdpFn3 f = (CdpFn3)GetProcAddress(core, c0 == L"cdpdrag" ? "EgCdpDragCall" : "EgCdpTypeCall");
        if (!f) { PrintW(L"[ERROR] CDP export function not found\r\n"); FreeLibrary(core); return false; }
        std::string a = WtoU(rest[0]);
        // cdptype: 第 2 参可能是选择器，第 3 参是 url 匹配
        std::string b = WtoU(rest[1]);
        std::string c = rest.size() >= 3 ? WtoU(JoinTail(rest, 2)) : "";
        char buf[65536] = "";
        int okc = f(a.c_str(), b.c_str(), c.c_str(), buf, sizeof(buf));
        PrintUtf8(buf);
        FreeLibrary(core);
        return okc != 0;
    }
    else if (c0 == L"cdptabs" || c0 == L"cdpactivate") {
        // cdptabs / cdpactivate "url匹配子串"
        std::wstring match = c0 == L"cdptabs" ? L"" : JoinTail(toks, i + 1);
        if (c0 == L"cdpactivate" && match.empty()) {
            PrintW(L"[ERROR] Usage: cdpactivate \"url match substring\"\r\n");
            return false;
        }
        const char* fn = c0 == L"cdptabs" ? "EgCdpTabsCall" : "EgCdpActivateCall";
        std::string out;
        bool ok = CdpLocal(fn, WtoU(match).c_str(), "", out);
        PrintUtf8(out);
        return ok;
    }
    else if (c0 == L"click") {
        // click at (x,y) —— 物理坐标点击（优先）
        if (i + 2 < toks.size() && LowerW(toks[i + 1]) == L"at" && toks[i + 2].find(L'(') != std::wstring::npos) {
            std::wstring coord = toks[i + 2];
            size_t lp = coord.find(L'('), cp = coord.find(L')'), cm = coord.find(L',');
            if (lp == std::wstring::npos || cp == std::wstring::npos || cm == std::wstring::npos) {
                PrintW(L"[ERROR] Usage: click at (x,y)\r\n"); return false;
            }
            p.x = _wtol(coord.substr(lp + 1, cm - lp - 1).c_str());
            p.y = _wtol(coord.substr(cm + 1, cp - cm - 1).c_str());
            strncpy(p.cmd, EG_CMD_CLICKAT, 23);
            p.valid = true;
        }
        else {
            std::wstring btn = next();
            if (btn == L"left" || btn == L"right") p.arg2 = (btn == L"left") ? "left" : "right";
            else { p.arg2 = "left"; i--; } // 未指定按键，回退一格把该 token 计入名称
            // click [left|right] at (x,y) —— 指定按键的坐标点击
            if (i + 2 < toks.size() && LowerW(toks[i + 1]) == L"at" && toks[i + 2].find(L'(') != std::wstring::npos) {
                std::wstring coord = toks[i + 2];
                size_t lp = coord.find(L'('), cp = coord.find(L')'), cm = coord.find(L',');
                if (lp == std::wstring::npos || cp == std::wstring::npos || cm == std::wstring::npos) {
                    PrintW(L"[ERROR] Usage: click [left|right] at (x,y)\r\n"); return false;
                }
                p.x = _wtol(coord.substr(lp + 1, cm - lp - 1).c_str());
                p.y = _wtol(coord.substr(cm + 1, cp - cm - 1).c_str());
                strncpy(p.cmd, EG_CMD_CLICKAT, 23);
                if (p.arg2[0] == 'r') p.arg1 = "right"; // 右键标记
                p.valid = true;
            }
            else {
                std::wstring name = JoinTail(toks, i + 1);
                if (!name.empty()) p.arg1 = WtoU(name);
                strncpy(p.cmd, EG_CMD_CLICK, 23);
                p.valid = true;
            }
        }
    }
    else if (c0 == L"dragat") {
        // dragat (x1,y1) to (x2,y2) —— 坐标版拖拽（真实光标）
        long x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        if (i + 3 >= toks.size() || LowerW(toks[i + 2]) != L"to") {
            PrintW(L"[ERROR] Usage: dragat (x1,y1) to (x2,y2)\r\n"); return false;
        }
        if (!ParseXY(toks[i + 1], x1, y1)) { PrintW(L"[ERROR] Usage: dragat (x1,y1) to (x2,y2)\r\n"); return false; }
        if (!ParseXY(toks[i + 3], x2, y2)) { PrintW(L"[ERROR] Usage: dragat (x1,y1) to (x2,y2)\r\n"); return false; }
        p.x = x1; p.y = y1; p.a = x2; p.b = y2;
        strncpy(p.cmd, EG_CMD_DRAGAT, 23);
        p.valid = true;
    }
    else if (c0 == L"drag") {
        // 收集到 "to" 为止的 token 拼接为名称（兼容引号与 PowerShell 吞引号两种形态）
        std::vector<std::wstring> parts;
        size_t j = i + 1;
        while (j < toks.size() && LowerW(toks[j]) != L"to") { parts.push_back(toks[j]); j++; }
        std::wstring name;
        for (size_t k = 0; k < parts.size(); k++) {
            if (k) name += L" ";
            name += parts[k];
        }
        // 坐标容错：(800,600) / 800,600 / 800 600 / "(800" "600)" 等碎片渐进拼接
        long x = 0, y = 0;
        bool got = false;
        std::wstring acc;
        for (size_t k2 = j + 1; k2 < toks.size() && !got; k2++) {
            if (!acc.empty()) acc += L" ";
            acc += toks[k2];
            got = ParseXY(acc, x, y);
        }
        if (name.empty() || !got) {
            PrintW(L"[ERROR] Usage: drag \"element or window name\" to (x,y)\r\n"); return false;
        }
        p.arg1 = WtoU(name);
        p.x = x; p.y = y;
        strncpy(p.cmd, EG_CMD_DRAG, 23);
        p.valid = true;
    }
    else if (c0 == L"gettext") {
        // 容错：支持 at"name" from"N%" to"N%" 紧贴写法与 PowerShell 吞引号后的 atName fromN% toN%
        size_t k = i + 1;
        std::wstring first = (k < toks.size()) ? toks[k] : L"";
        std::wstring firstL = LowerW(first);
        if (firstL == L"at") { k++; }
        else if (firstL.rfind(L"at", 0) == 0 && firstL.size() > 2) { toks[k] = first.substr(2); } // 剥离 at 前缀
        // 名称收集到 "from"/"fromN%" 为止
        size_t e = k;
        long pa = 0, pb = 100;
        bool haveFrom = false;
        while (e < toks.size()) {
            std::wstring tl = LowerW(toks[e]);
            if (tl == L"from" || tl.rfind(L"from", 0) == 0) { haveFrom = true; break; }
            e++;
        }
        std::wstring name;
        for (size_t m = k; m < e; m++) {
            if (m > k) name += L" ";
            name += toks[m];
        }
        if (haveFrom) {
            std::wstring fv = LowerW(toks[e]) == L"from" ? ((e + 1 < toks.size()) ? toks[e + 1] : L"100")
                                                         : toks[e].substr(4);
            ParsePercent(fv, pa);
            size_t tPos = e + (LowerW(toks[e]) == L"from" ? 2 : 1);
            if (tPos < toks.size()) {
                std::wstring tv = LowerW(toks[tPos]);
                if (tv == L"to" || tv.rfind(L"to", 0) == 0) {
                    std::wstring pv = (tv == L"to") ? ((tPos + 1 < toks.size()) ? toks[tPos + 1] : L"100")
                                                    : toks[tPos].substr(2);
                    ParsePercent(pv, pb);
                }
            }
        }
        p.arg1 = WtoU(name);
        p.a = pa; p.b = pb;
        strncpy(p.cmd, EG_CMD_GETTEXT, 23);
        p.valid = true;
    }
    else if (c0 == L"getimage") {
        std::wstring name = JoinTail(toks, i + 1);
        if (name.empty()) { PrintW(L"[ERROR] Usage: getimage \"image name\"\r\n"); return false; }
        p.arg1 = WtoU(name);
        strncpy(p.cmd, EG_CMD_GETIMG, 23);
        p.valid = true;
    }
    else if (c0 == L"send") {
        // send "text" wait(0.5) "text2" —— 序列编码为 \x01T<text> / \x01W<sec>
        std::string seq;
        std::wstring accText;
        auto flushText = [&]() {
            if (!accText.empty()) { seq += "\x01T" + WtoU(accText); accText.clear(); }
        };
        for (size_t k = i + 1; k < toks.size(); k++) {
            std::wstring t = toks[k];
            std::wstring tl = LowerW(t);
            if (tl.rfind(L"wait(", 0) == 0 && tl.size() > 6 && tl.back() == L')') {
                flushText();
                seq += "\x01W" + WtoU(t.substr(5, t.size() - 6));
            }
            else if (tl == L"wait" && k + 1 < toks.size()) {
                flushText();
                seq += "\x01W" + WtoU(toks[++k]);
            }
            else {
                if (!accText.empty()) accText += L" ";
                accText += t;
            }
        }
        flushText();
        if (seq.empty()) { PrintW(L"[ERROR] Usage: send \"text\" wait(sec) \"second text\" (inside quotes supports [Ctrl]/[Win]/[Alt]/[Shift]/[Enter]/\\n)\r\n"); return false; }
        if (seq.size() > sizeof(((EgRequest*)0)->extra) - 1) { PrintW(L"[ERROR] send sequence too long\r\n"); return false; }
        // 序列写入 extra 字段直接发送（超出 arg1/arg2 容量）
        EgRequest req{};
        req.magic = EG_REQ_MAGIC;
        strncpy(req.cmd, EG_CMD_SEND, sizeof(req.cmd) - 1);
        strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
        strncpy(req.extra, seq.c_str(), sizeof(req.extra) - 1);
        std::string resp; bool rok = false;
        if (!SendRequest(req, resp, rok)) { PrintW(L"[ERROR] Cannot connect to the Perlucid engine\r\n"); return false; }
        PrintUtf8(resp);
        return rok;
    }
    else if (c0 == L"sendpost") {
        // sendpost "text" wait(0.5) "text2" —— PostMessage 直投键盘焦点 HWND（绕过 TSF/SendInput）
        // 适用：Chromium DevTools 控制台提示符、网页编辑器（MathQuill 等）SendInput 字符失效场景
        std::string seq;
        std::wstring accText;
        auto flushText2 = [&]() {
            if (!accText.empty()) { seq += "\x01T" + WtoU(accText); accText.clear(); }
        };
        for (size_t k = i + 1; k < toks.size(); k++) {
            std::wstring t = toks[k];
            std::wstring tl = LowerW(t);
            if (tl.rfind(L"wait(", 0) == 0 && tl.size() > 6 && tl.back() == L')') {
                flushText2();
                seq += "\x01W" + WtoU(t.substr(5, t.size() - 6));
            }
            else if (tl == L"wait" && k + 1 < toks.size()) {
                flushText2();
                seq += "\x01W" + WtoU(toks[++k]);
            }
            else {
                if (!accText.empty()) accText += L" ";
                accText += t;
            }
        }
        flushText2();
        if (seq.empty()) { PrintW(L"[ERROR] Usage: sendpost \"text\" (supports [Enter]/[Tab]/[BS]/[Esc]/\\n; [Ctrl] modifier combos not supported)\r\n"); return false; }
        if (seq.size() > sizeof(((EgRequest*)0)->extra) - 1) { PrintW(L"[ERROR] sendpost sequence too long\r\n"); return false; }
        EgRequest req{};
        req.magic = EG_REQ_MAGIC;
        strncpy(req.cmd, EG_CMD_SENDPOST, sizeof(req.cmd) - 1);
        strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
        strncpy(req.extra, seq.c_str(), sizeof(req.extra) - 1);
        std::string resp; bool rok = false;
        if (!SendRequest(req, resp, rok)) { PrintW(L"[ERROR] Cannot connect to the Perlucid engine\r\n"); return false; }
        PrintUtf8(resp);
        return rok;
    }
    else if (c0 == L"wait" || LowerW(toks[i]).rfind(L"wait(", 0) == 0) {
        // 独立 wait 命令：wait(2) 或 wait 2 —— CLI 本地等待
        std::wstring num;
        std::wstring t = toks[i];
        std::wstring tl = LowerW(t);
        if (tl.rfind(L"wait(", 0) == 0 && tl.size() > 6 && tl.back() == L')') {
            num = t.substr(5, t.size() - 6); // wait(3)
        }
        else if (i + 1 < toks.size()) {
            num = toks[i + 1];               // wait 3
        }
        wchar_t* end = NULL;
        double sec = wcstod(num.c_str(), &end);
        if (sec <= 0) { PrintW(L"[ERROR] Usage: wait(2) or wait 2\r\n"); return false; }
        wchar_t msg[64];
        _snwprintf(msg, 63, L"[OK] waited %.1fs\r\n", sec);
        PrintW(msg);
        Sleep((DWORD)(sec * 1000));
        return true;
    }
    else if (c0 == L"clip") {
        // clip "文本" —— 设置剪贴板（\n→换行 \t→Tab 转义），配合 send "[Ctrl] v" 粘贴（绕过 IME）
        std::wstring text = JoinTail(toks, i + 1);
        std::wstring decoded;
        for (size_t k = 0; k < text.size(); k++) {
            if (text[k] == L'\\' && k + 1 < text.size()) {
                wchar_t e = text[k + 1];
                if (e == L'n') { decoded += L'\n'; k++; continue; }
                if (e == L't') { decoded += L'\t'; k++; continue; }
                if (e == L'\\') { decoded += L'\\'; k++; continue; }
            }
            decoded += text[k];
        }
        if (text.empty()) {
            // clip（无参数）—— 读取剪贴板文本（配合 Ctrl+A/Ctrl+C 读取 MathQuill 表达式 LaTeX）
            if (!OpenClipboard(NULL)) { PrintW(L"[ERROR] Failed to open the clipboard\r\n"); return false; }
            HANDLE hd = GetClipboardData(CF_UNICODETEXT);
            if (hd) {
                wchar_t* pw = (wchar_t*)GlobalLock(hd);
                if (pw) { PrintW(std::wstring(L"[CLIP] ") + pw); GlobalUnlock(hd); }
                else PrintW(L"[CLIP] (empty)");
            }
            else PrintW(L"[CLIP] (no text)");
            CloseClipboard();
            return true;
        }
        if (decoded.empty()) { PrintW(L"[ERROR] Usage: clip \"text\" (no argument = read the clipboard)\r\n"); return false; }
        if (!OpenClipboard(NULL)) { PrintW(L"[ERROR] Failed to open the clipboard\r\n"); return false; }
        EmptyClipboard();
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (decoded.size() + 1) * sizeof(wchar_t));
        if (!h) { CloseClipboard(); PrintW(L"[ERROR] Memory allocation failed\r\n"); return false; }
        memcpy(GlobalLock(h), decoded.c_str(), (decoded.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) {
            GlobalFree(h); CloseClipboard(); PrintW(L"[ERROR] Failed to write to the clipboard\r\n"); return false;
        }
        CloseClipboard();
        wchar_t msg[64];
        _snwprintf(msg, 63, L"[OK] clipboard set (%d chars)\r\n", (int)decoded.size());
        PrintW(msg);
        return true;
    }
    else if (c0 == L"setvalue" || c0 == L"setval") {
        // setvalue "元素名" "内容"（无引号容错：首个 token 为名称，其余拼接为内容）
        std::wstring name = next();
        std::wstring value = JoinTail(toks, i + 1);
        if (name.empty() || value.empty()) { PrintW(L"[ERROR] Usage: setvalue \"element name\" \"content\"\r\n"); return false; }
        p.arg1 = WtoU(name);
        p.arg2 = WtoU(value);
        strncpy(p.cmd, EG_CMD_SETVAL, 23);
        p.valid = true;
    }
    else if (c0 == L"telluser") {
        // telluser "markdown文本" —— 在屏幕右下角消息窗口向用户展示信息（\n 换行，\t Tab）
        std::wstring text = JoinTail(toks, i + 1);
        std::wstring decoded;
        for (size_t k = 0; k < text.size(); k++) {
            if (text[k] == L'\\' && k + 1 < text.size()) {
                wchar_t e = text[k + 1];
                if (e == L'n') { decoded += L'\n'; k++; continue; }
                if (e == L't') { decoded += L'\t'; k++; continue; }
                if (e == L'\\') { decoded += L'\\'; k++; continue; }
            }
            decoded += text[k];
        }
        if (decoded.empty()) { PrintW(L"[ERROR] Usage: telluser \"markdown text\" (supports # heading / - list / **bold** / `code`, \\n newline)\r\n"); return false; }
        if (decoded.size() > sizeof(((EgRequest*)0)->extra) - 1) { PrintW(L"[ERROR] Message too long (limit about 4000 characters)\r\n"); return false; }
        EgRequest req{};
        req.magic = EG_REQ_MAGIC;
        strncpy(req.cmd, EG_CMD_TELLUSER, sizeof(req.cmd) - 1);
        strncpy(req.path, "~", sizeof(req.path) - 1);
        std::string u = WtoU(decoded);
        strncpy(req.extra, u.c_str(), sizeof(req.extra) - 1);
        std::string resp; bool rok = false;
        if (!SendRequest(req, resp, rok)) { PrintW(L"[ERROR] Cannot connect to the Perlucid engine\r\n"); return false; }
        PrintUtf8(resp);
        return rok;
    }
    else if (c0 == L"stop" || c0 == L"shutdown" || c0 == L"off") {
        // 关闭引擎进程：绿光晕/虚拟光标/消息窗随进程退出消失
        DoStop();
        return true;
    }
    else if (c0 == L"unlock") {
        // 强制解除会话锁（逃生通道）
        DeleteFileW(SessionLockPath().c_str());
        PrintW(L"[OK] Session lock released\r\n");
        return true;
    }
    else if (c0 == L"loadmod") {
        // loadmod "路径" —— 校验并安装 .plmod 模组（失败抛错误）
        return DoLoadMod(JoinTail(toks, i + 1)) == 0;
    }
    else if (c0 == L"unloadmod") {
        // unloadmod "模组名" —— 从 mods 目录卸载
        return DoUnloadMod(JoinTail(toks, i + 1)) == 0;
    }
    else if (c0 == L"restart") {
        strncpy(p.cmd, EG_CMD_RESTART, 23);
        p.valid = true;
    }
    else {
        // 模组宏调度：两种形式 —— ① 裸宏名（首个匹配的模组）② "模组名 宏名"（命名空间调用）
        std::vector<std::wstring> warns;
        std::vector<EgMod> mods;
        LoadInstalledMods(mods, &warns);
        for (auto& w : warns) PrintW(L"[WARN] Skipping broken mod " + w + L"\r\n");
        // ② 命名空间：c0 == 模组名，toks[i+1] == 宏名
        if (toks.size() > i + 1) {
            for (auto& mod : mods) {
                if (LowerW(mod.name) != c0) continue;
                std::wstring mn = LowerW(toks[i + 1]);
                for (auto& m : mod.macros)
                    if (LowerW(m.name) == mn) {
                        std::vector<std::wstring> args(toks.begin() + i + 2, toks.end());
                        return RunMacro(mod, m, args, path);
                    }
                PrintW(L"[ERROR] Mod '" + mod.name + L"' has no macro '" + toks[i + 1] + L"' (run list mods to see available macros)\r\n");
                return false;
            }
        }
        // ① 裸宏名：遍历全部模组，首个匹配者胜出
        std::vector<std::wstring> args(toks.begin() + i + 1, toks.end());
        for (auto& mod : mods)
            for (auto& m : mod.macros)
                if (LowerW(m.name) == c0) return RunMacro(mod, m, args, path);
        // ② DLL 模组：c0 = 模组名，剩余 token = 宏名 + 参数
        {
            EgRequest req{};
            req.magic = EG_REQ_MAGIC;
            strncpy(req.cmd, EG_CMD_MODEXEC, 23);
            strncpy(req.arg1, WtoU(toks[i]).c_str(), 511);
            std::string payload;
            for (size_t k = i + 1; k < toks.size(); k++) {
                if (k > i + 1) payload += '\x1F';
                payload += WtoU(toks[k]);
            }
            strncpy(req.extra, payload.c_str(), 4095);
            std::string resp; bool ok = false;
            if (SendRequest(req, resp, ok)) {
                PrintUtf8(resp);
                return ok;
            }
        }
        PrintW((std::wstring(L"[ERROR] Unknown command: ") + toks[i] + L" (type help for help)\r\n").c_str());
        return false;
    }

    if (p.valid) return ExecuteParsed(p, path);
    return false;
}

// ---------------- 交互 Shell ----------------
static int Repl() {
    std::vector<std::wstring> segments; // 当前路径段，空 = ~
    for (;;) {
        std::wstring prompt = L"perlucid ~/";
        for (size_t k = 0; k < segments.size(); k++) {
            prompt += segments[k];
            if (k + 1 < segments.size()) prompt += L"/";
        }
        if (segments.empty()) prompt = L"perlucid ~> ";
        else prompt += L"> ";
        PrintW(prompt);
        std::wstring line = ReadLine();
        if (line == L"\x0001EXIT_EOF") break; // stdin EOF
        if (line.empty()) continue;
        TouchSessionLock(); // 持锁心跳：刷新最后活跃时间（防长会话被 TTL 过期抢走）
        std::vector<std::wstring> toks = Tokenize(line);
        if (toks.empty()) continue;
        std::wstring c0 = LowerW(toks[0]);
        if (c0 == L"exit" || c0 == L"quit" || c0 == L"q") break;
        if (c0 == L"activate" || c0 == L"cd") {
            std::wstring target = JoinTail(toks, 1);
            if (target.empty() || target == L"~") {
                segments.clear();
                PrintW(L"[OK] Switched back to the desktop root (explorer.exe)\r\n");
                continue;
            }
            // 组合完整新路径并让引擎验证
            std::string curPath = "~";
            for (auto& s : segments) {
                int m = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, NULL, 0, NULL, NULL);
                std::string u(m, 0); WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &u[0], m, NULL, NULL);
                if (!u.empty() && u.back() == '\0') u.pop_back();
                curPath += "/" + u;
            }
            std::string name;
            {
                int m = WideCharToMultiByte(CP_UTF8, 0, target.c_str(), -1, NULL, 0, NULL, NULL);
                name.resize(m); WideCharToMultiByte(CP_UTF8, 0, target.c_str(), -1, &name[0], m, NULL, NULL);
                if (!name.empty() && name.back() == '\0') name.pop_back();
            }
            std::string resp; bool ok = false;
            EgRequest req{};
            req.magic = EG_REQ_MAGIC;
            strncpy(req.cmd, EG_CMD_ACTIVATE, 23);
            strncpy(req.path, curPath.c_str(), sizeof(req.path) - 1);
            strncpy(req.arg1, name.c_str(), sizeof(req.arg1) - 1);
            if (!SendRequest(req, resp, ok)) { PrintW(L"[ERROR] Engine connection failed\r\n"); continue; }
            if (ok) {
                // 响应第一行是解析到的元素显示名，作为路径段
                size_t nl = resp.find("\r\n");
                std::string first = (nl == std::string::npos) ? resp : resp.substr(0, nl);
                int m = MultiByteToWideChar(CP_UTF8, 0, first.c_str(), (int)first.size(), NULL, 0);
                std::wstring seg(m, 0);
                if (m > 0) MultiByteToWideChar(CP_UTF8, 0, first.c_str(), (int)first.size(), &seg[0], m);
                segments.push_back(seg);
                PrintUtf8(resp);
            }
            else PrintUtf8(resp);
            continue;
        }
        // 其它命令：组装当前路径
        std::string curPath = "~";
        for (auto& s : segments) {
            int m = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, NULL, 0, NULL, NULL);
            std::string u(m, 0); WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &u[0], m, NULL, NULL);
            if (!u.empty() && u.back() == '\0') u.pop_back();
            curPath += "/" + u;
        }
        ParseAndRun(line, curPath);
    }
    return 0;
}

// ---------------- main ----------------
// 会话入口：若引擎不可达，SendRequest 内部会以当前用户自动拉起引擎（无 UAC）
static bool EnsureEngineAtSessionStart() {
    EgRequest req{};
    req.magic = EG_REQ_MAGIC;
    strncpy(req.cmd, EG_CMD_PING, sizeof(req.cmd) - 1);
    strncpy(req.path, "~", sizeof(req.path) - 1);
    std::string resp; bool ok = false;
    return SendRequest(req, resp, ok);
}

int wmain(int argc, wchar_t** argv) {
    // 控制台子系统 + 无控制台父进程（agent 隐藏 shell）时系统会分配新控制台（黑窗）。
    // stdout 被管道/文件捕获（agent 场景）时自动隐藏控制台窗口；真实终端交互（stdout=控制台）保持可见
    {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        bool interactive = out && out != INVALID_HANDLE_VALUE && GetFileType(out) == FILE_TYPE_CHAR;
        HWND con = GetConsoleWindow();
        if (!interactive && con) ShowWindow(con, SW_HIDE);
    }
    g_stdoutIsConsole = (GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), (LPDWORD)&g_stdoutIsConsole) != 0);
    UINT oldCp = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);

    // 特殊模式
    if (argc >= 2) {
        std::wstring a1 = LowerW(argv[1]);
        if (a1 == L"help" || a1 == L"?" || a1 == L"/?" || a1 == L"-?" || a1 == L"-h") { ShowHelp(); return 0; }
        if (a1 == L"status") { return CmdStatus(); }
        if (a1 == L"stop" || a1 == L"shutdown" || a1 == L"off") { return DoStop(); }
        if (a1 == L"unlock") {
            // 强制解除会话锁（逃生通道，永远可用）
            DeleteFileW(SessionLockPath().c_str());
            PrintW(L"[OK] Session lock released\r\n");
            return 0;
        }
        if (a1 == L"install") {
            if (CallCoreExport(L"EgInstallService")) {
                PrintW(L"[OK] Login autostart configured (HKCU Run key; with a password set, autostarts the remote control standby process, otherwise autostarts the engine), no UAC throughout\r\n");
                AddDirToUserPath();
                return 0;
            }
            PrintW(L"[ERROR] Install failed (perlucid_engine.exe not found or registry write failed)\r\n");
            return 1;
        }
        if (a1 == L"uninstall") {
            CallCoreExport(L"EgUninstallService");
            RemoveDirFromUserPath();
            ClearAgentIntroFlag();
            // 旧 SYSTEM 服务残留检查
            SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SERVICE_QUERY_STATUS);
            if (scm) {
                SC_HANDLE svc = OpenServiceW(scm, L"PerlucidSvc", SERVICE_QUERY_STATUS);
                if (svc) {
                    PrintW(L"[TIP] Legacy SYSTEM service still present (cannot be deleted without administrator privileges),\r\nrun as administrator: sc delete PerlucidSvc\r\n");
                    CloseServiceHandle(svc);
                }
                CloseServiceHandle(scm);
            }
            PrintW(L"[OK] Uninstalled (removed login autostart + stopped the user-mode engine)\r\n");
            return 0;
        }
        if (a1 == L"set") {
            // set password "****" —— confirm 告示重输，不一致抛错
            if (argc >= 3 && LowerW(argv[2]) == L"password")
                return CmdSetPassword(argc >= 4 ? argv[3] : L"");
            PrintW(L"[ERROR] Usage: perlucid set password \"****\"\r\n");
            return 1;
        }
        if (a1 == L"record") {
            // 桌面录制：窗口事件流 + 同步录屏帧（纯监控，不碰引擎）
            std::vector<std::wstring> ra;
            for (int k = 2; k < argc; k++) ra.push_back(argv[k]);
            return CmdRecord(ra);
        }
        if (a1 == L"remote") {
            // 远控命令族：list / serve / <ip> <命令...>
            std::vector<std::wstring> rt;
            for (int k = 2; k < argc; k++) rt.push_back(argv[k]);
            if (rt.empty()) {
                PrintW(L"[ERROR] Usage: perlucid remote list | serve [--lan] [--shell] | <ip[:port]> <command...> --password \"****\"\r\n");
                return 1;
            }
            if (LowerW(rt[0]) == L"list") return CmdRemoteList();
            if (LowerW(rt[0]) == L"serve") {
                std::vector<std::wstring> opts(rt.begin() + 1, rt.end());
                return CmdRemoteServe(opts);
            }
            return CmdRemoteExec(rt);
        }
        if (a1 == L"--console") {
            // 引擎测试模式（当前用户，非 SYSTEM）
            wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
            wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
            wchar_t dll[MAX_PATH]; _snwprintf(dll, MAX_PATH - 1, L"%s\\perlucid_core.dll", dir);
            HMODULE core = LoadLibraryW(dll);
            if (!core) { PrintW(L"[ERROR] perlucid_core.dll not found\r\n"); return 1; }
            typedef void (*RunFn)();
            RunFn run = (RunFn)GetProcAddress(core, "EgRunPipeServer");
            if (!run) return 1;
            PrintW(L"[INFO] Engine test mode running (as current user)... Ctrl+C to exit\r\n");
            run();
            return 0;
        }
        // 单命令模式：本次会话默认 activate ~
        // 会话锁：另一会话运行中则拒绝（防多 agent 抢夺控制权）
        std::wstring lockErr;
        if (!AcquireSessionLock(lockErr)) { PrintW(lockErr); SetConsoleOutputCP(oldCp); return 1; }
        if (!EnsureEngineAtSessionStart()) {
            ReleaseSessionLock();
            PrintW(L"[ERROR] Perlucid engine unreachable (auto-spawn failed). Run `perlucid install` to configure login autostart,\r\nor run perlucid_engine.exe --console manually to debug\r\n");
            SetConsoleOutputCP(oldCp);
            return 1;
        }
        if (g_engineNewlySpawned) PrintAgentIntro();
        std::wstring line = argv[1];
        for (int k = 2; k < argc; k++) {
            line += L" ";
            if (wcschr(argv[k], L' ')) { line += L"\""; line += argv[k]; line += L"\""; } // 含空格参数重组引号（模组宏参数）
            else line += argv[k];
        }
        bool ok = ParseAndRun(line, "~");
        ReleaseSessionLock();
        SetConsoleOutputCP(oldCp);
        return ok ? 0 : 1;
    }

    // 交互 REPL：先拿会话锁（同一时刻只允许一个会话）
    ShowHelp(); // 无参数运行 = 先打使用说明，再进交互会话
    std::wstring lockErr;
    if (!AcquireSessionLock(lockErr)) { PrintW(lockErr); SetConsoleOutputCP(oldCp); return 1; }
    if (!EnsureEngineAtSessionStart()) {
        ReleaseSessionLock();
        PrintW(L"[ERROR] Perlucid engine unreachable (auto-spawn failed). Run `perlucid install` to configure login autostart,\r\nor run perlucid_engine.exe --console manually to debug\r\n");
        SetConsoleOutputCP(oldCp);
        return 1;
    }
    if (g_engineNewlySpawned) PrintAgentIntro();
    int rc = Repl();
    ReleaseSessionLock();
    SetConsoleOutputCP(oldCp);
    return rc;
}
