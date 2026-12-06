// perlucid_remote.exe：局域网远控守护进程（网络面，常驻）
// 职责边界（敏感行为分散原则：本进程只做网络，不碰 UIA；执行全部转给引擎管道，协议零改动）
//   - TCP 监听（默认 127.0.0.1:3779，--lan 绑 0.0.0.0 供内网访问）
//   - UDP beacon 广播（3778 端口每 5s，供 `perlucid remote list` 内网发现）
//   - 挑战-响应认证（nonce 防重放；auth.dat 存 salt+hash，不存明文）
//   - 认证成功才拉起引擎（绿光自动弹出，被控者可见）
//   - 每个活跃会话弹出置顶"结束控制"红按钮窗口，被控者可随时一键断开
//   - shell 会话（需 --shell 开启）弹出屏幕告示，逐条命令写审计日志
//   - 命令逐条分类（observe/control）+ 审计日志 audit.log
// 用法：
//   perlucid_remote.exe [--lan] [--port N] [--shell] [--stop]
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "perlucid_ipc.h"
#include "perlucid_remote.h"

// ---------------- 全局配置 ----------------
static bool  g_lan = false;        // --lan：绑 0.0.0.0（默认仅回环）
static bool  g_shell = false;      // --shell：允许 shell 类会话
static WORD  g_port = EG_REMOTE_TCP_PORT_DEFAULT;
static wchar_t g_dir[MAX_PATH];         // 本 exe 目录（bin\remote）
static wchar_t g_authPath[MAX_PATH];    // exe_dir\auth.dat
static wchar_t g_auditPath[MAX_PATH];   // exe_dir\audit.log
static HANDLE g_stopEvent = NULL;  // Local\PerlucidRemoteExit
static HANDLE g_instMutex = NULL;  // Local\PerlucidRemoteMutex 单实例

static void Die(const char* utf8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    std::wstring w(n, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
    MessageBoxW(NULL, w.c_str(), L"Perlucid Remote", MB_ICONERROR | MB_TOPMOST);
    ExitProcess(1);
}

// ---------------- 密码存取（auth.dat：一行 "salthex:Hhex"）----------------
static bool LoadAuth(std::vector<BYTE>& salt, std::vector<BYTE>& hash) {
    HANDLE f = CreateFileW(g_authPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[256] = "";
    DWORD rd = 0;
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

// ---------------- 引擎转发（与 CLI 相同的管道协议，自动拉起引擎）----------------
static bool SendToEngine(const EgRequest& req, std::string& out, bool& ok) {
    // 两轮：先直连；失败则拉起引擎（绿光随之出现）再等管道就绪
    for (int round = 0; round < 2; round++) {
        int maxAttempts = round == 0 ? 3 : 30;
        for (int attempt = 0; attempt < maxAttempts; attempt++) {
            HANDLE pipe = CreateFileW(EG_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (pipe != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                if (!WriteFile(pipe, &req, sizeof(req), &wr, NULL)) { CloseHandle(pipe); return false; }
                EgRespHdr hdr{};
                DWORD rd = 0;
                if (!ReadFile(pipe, &hdr, sizeof(hdr), &rd, NULL) || hdr.magic != EG_RSP_MAGIC) { CloseHandle(pipe); return false; }
                out.resize(hdr.len);
                if (hdr.len && !ReadFile(pipe, &out[0], hdr.len, &rd, NULL)) { CloseHandle(pipe); return false; }
                ok = hdr.ok != 0;
                CloseHandle(pipe);
                return true;
            }
            if (GetLastError() == ERROR_PIPE_BUSY) { WaitNamedPipeW(EG_PIPE_NAME, 3000); continue; }
            Sleep(150);
        }
        if (round == 1) return false;
        // 拉起引擎（exe_dir\..\perlucid_engine.exe --bg，用户态无 UAC）
        wchar_t exe[MAX_PATH];
        _snwprintf(exe, MAX_PATH - 1, L"%s\\..\\perlucid_engine.exe", g_dir);
        wchar_t cmd[MAX_PATH + 16];
        _snwprintf(cmd, MAX_PATH + 15, L"\"%s\" --bg", exe);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                            CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                            NULL, NULL, &si, &pi)) {
            EgRemoteAudit(g_auditPath, "spawn engine FAILED");
            return false;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        EgRemoteAudit(g_auditPath, "engine spawned (green overlay on)");
    }
    return false;
}

// ---------------- 共享告示窗口（daemon 常驻唯一 GUI：状态 + AI 对话框 + 结束控制）----------------
// 设计约定：GUI 只此一个窗口——远控状态、AI(telluser) 消息日志、"结束控制"红按钮共用；
// 消息跨会话留存；被控者关掉窗口只是隐藏（下次有会话/消息自动恢复显示）
struct SessionCtx {
    SOCKET sock;
    std::wstring ip;
    std::wstring modeText;   // 观察屏幕 / 操控屏幕 / shell
    HANDLE stopRequest;      // 结束控制按下 → 会话线程终止
    HANDLE shellJob;         // 当前 shell 作业对象（结束控制时整树终止）
};

static CRITICAL_SECTION g_sessionsCS;
static std::vector<SessionCtx*> g_sessions;  // 活跃会话（结束控制要全部终止）
static HWND g_uiWnd = NULL;

static HBRUSH g_redBrush = NULL;
static void DrawEndButton(HDC dc, HWND btn, bool active) {
    RECT rc; GetClientRect(btn, &rc);
    if (!g_redBrush) g_redBrush = CreateSolidBrush(RGB(200, 30, 30));
    FillRect(dc, &rc, active ? g_redBrush : GetSysColorBrush(COLOR_BTNFACE));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, active ? RGB(255, 255, 255) : GetSysColor(COLOR_GRAYTEXT));
    wchar_t text[64] = L"";
    GetWindowTextW(btn, text, 63);
    HFONT old = (HFONT)SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
}

static const wchar_t* const UI_CLASS = L"PerlucidRemoteCtlWnd";
static LRESULT CALLBACK UiWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HWND status = CreateWindowExW(0, L"STATIC",
            L"Remote daemon running\nNo active remote session",
            WS_CHILD | WS_VISIBLE, 16, 12, 300, 36, hwnd, (HMENU)2, NULL, NULL);
        SendMessageW(status, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        // AI 对话框：远控会话的 telluser 消息全部显示在这里（GUI 只此一个窗口，消息跨会话留存）
        HWND msgs = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                    WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY |
                                    ES_AUTOVSCROLL | WS_VSCROLL,
                                    16, 54, 300, 290, hwnd, (HMENU)3, NULL, NULL);
        SendMessageW(msgs, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
        SendMessageW(msgs, EM_SETLIMITTEXT, 0x7FFFFFFF, 0);
        CreateWindowExW(0, L"BUTTON", L"End Control",
                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                        16, 352, 300, 40, hwnd, (HMENU)1, NULL, NULL);
        SetTimer(hwnd, 1, 1000, NULL); // 1s 状态刷新
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            // 状态行 + 按钮可用态刷新
            EnterCriticalSection(&g_sessionsCS);
            size_t n = g_sessions.size();
            std::wstring latest;
            if (n) latest = g_sessions.back()->ip + L"  " + g_sessions.back()->modeText;
            LeaveCriticalSection(&g_sessionsCS);
            wchar_t txt[256];
            if (n) _snwprintf(txt, 255, L"This machine is under remote control (informed notice)\n%zu active session(s) · latest: %s", n, latest.c_str());
            else    _snwprintf(txt, 255, L"Remote daemon running\nNo active remote session");
            SetDlgItemTextW(hwnd, 2, txt);
            InvalidateRect(GetDlgItem(hwnd, 1), NULL, FALSE);
            return 0;
        }
        break;
    case WM_APP + 1: {
        // 会话线程投递的 telluser 消息：追加到 AI 对话框（带时间戳）
        wchar_t* text = (wchar_t*)wp;
        if (text) {
            HWND edit = GetDlgItem(hwnd, 3);
            SYSTEMTIME st; GetLocalTime(&st);
            wchar_t ts[40];
            _snwprintf(ts, 39, L"[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
            int len = GetWindowTextLengthW(edit);
            SendMessageW(edit, EM_SETSEL, len, len);
            SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)ts);
            SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)text);
            SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
            delete[] text;
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* di = (DRAWITEMSTRUCT*)lp;
        EnterCriticalSection(&g_sessionsCS);
        bool active = !g_sessions.empty();
        LeaveCriticalSection(&g_sessionsCS);
        DrawEndButton(di->hDC, di->hwndItem, active);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == 1 && HIWORD(wp) == BN_CLICKED) {
            // 被控者一键结束全部远控：断开 socket + 整树终止 shell 作业
            EnterCriticalSection(&g_sessionsCS);
            std::vector<SessionCtx*> list = g_sessions;
            LeaveCriticalSection(&g_sessionsCS);
            for (SessionCtx* s : list) {
                SetEvent(s->stopRequest);
                shutdown(s->sock, SD_BOTH);
                if (s->shellJob) TerminateJobObject(s->shellJob, 1);
            }
            return 0;
        }
        break;
    case WM_CLOSE:
        // 只允许隐藏（知情告示面不能被永久关掉），有会话/消息时自动恢复
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI RemoteUIThread(LPVOID) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = UiWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = UI_CLASS;
    RegisterClassW(&wc);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    g_uiWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, UI_CLASS, L"Perlucid Remote",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                              work.right - 356, work.bottom - 470, 340, 428,
                              NULL, NULL, GetModuleHandleW(NULL), NULL);
    ShowWindow(g_uiWnd, SW_SHOWNOACTIVATE); // 不抢被控者焦点
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// ---------------- shell 执行（cmd /c，输出 OEM→UTF-8，120s 超时防挂死）----------------
struct ShellOut {
    std::string data;
    CRITICAL_SECTION cs;
};
static DWORD WINAPI ShellReadThread(LPVOID param) {
    HANDLE pipe = (HANDLE)((void**)param)[0];
    ShellOut* out = (ShellOut*)((void**)param)[1];
    char buf[4096];
    DWORD rd = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &rd, NULL) && rd) {
        EnterCriticalSection(&out->cs);
        out->data.append(buf, rd);
        LeaveCriticalSection(&out->cs);
    }
    return 0;
}
static bool RunShell(const std::string& cmdUtf8, std::string& out, bool& ok, HANDLE* jobOut) {
    int wn = MultiByteToWideChar(CP_UTF8, 0, cmdUtf8.c_str(), -1, NULL, 0);
    std::wstring cmdline(wn, 0);
    MultiByteToWideChar(CP_UTF8, 0, cmdUtf8.c_str(), -1, &cmdline[0], wn);
    SECURITY_ATTRIBUTES sa{ sizeof(sa), NULL, TRUE };
    HANDLE outR = NULL, outW = NULL;
    if (!CreatePipe(&outR, &outW, &sa, 0)) { out = "failed to create pipe"; ok = false; return true; }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = si.hStdError = outW;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring full = L"cmd.exe /c " + cmdline;
    wchar_t self[MAX_PATH]; GetModuleFileNameW(NULL, self, MAX_PATH);
    wchar_t* slash = wcsrchr(self, L'\\'); if (slash) *(slash + 1) = 0;
    PROCESS_INFORMATION pi{};
    // shell 黑窗隐藏（SW_HIDE），但屏幕上已有会话控制窗 + 首条命令告示窗
    if (!CreateProcessW(NULL, &full[0], NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, NULL, self, &si, &pi)) {
        CloseHandle(outR); CloseHandle(outW);
        out = "failed to start cmd.exe"; ok = false;
        return true;
    }
    CloseHandle(outW);
    // Job Object：结束控制/超时杀整棵进程树（cmd 的孙进程也握着管道写端，只杀 cmd 会导致
    // reader 线程永远等不到 EOF —— 必须整树终止）
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
        AssignProcessToJobObject(job, pi.hProcess);
    }
    if (jobOut) *jobOut = job;
    ShellOut so{};
    InitializeCriticalSection(&so.cs);
    void* thrArgs[2] = { outR, &so };
    HANDLE reader = CreateThread(NULL, 0, ShellReadThread, thrArgs, 0, NULL);
    // 120s 超时：整树终止（读取线程随管道 EOF 退出）
    DWORD wait = WaitForSingleObject(pi.hProcess, 120000);
    if (wait == WAIT_TIMEOUT && job) TerminateJobObject(job, 1);
    // reader 必须等 EOF（整树死后必然 EOF），否则栈上 ShellOut 被提前销毁 → UAF 崩溃
    WaitForSingleObject(reader, INFINITE);
    CloseHandle(reader);
    CloseHandle(outR);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    EnterCriticalSection(&so.cs);
    out = so.data;
    LeaveCriticalSection(&so.cs);
    DeleteCriticalSection(&so.cs);
    if (job) CloseHandle(job); // KILL_ON_JOB_CLOSE：进程树若还活着会一并终止
    if (jobOut && *jobOut == job) *jobOut = NULL;
    // OEM（GBK 控制台输出）→ UTF-8
    int n = MultiByteToWideChar(CP_OEMCP, 0, out.data(), (int)out.size(), NULL, 0);
    std::wstring w(n, 0);
    if (n) MultiByteToWideChar(CP_OEMCP, 0, out.data(), (int)out.size(), &w[0], n);
    int u = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string utf8(u, 0);
    if (u) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &utf8[0], u, NULL, NULL);
    out = utf8;
    ok = (code == 0);
    return true;
}

// ---------------- shell 告示窗（15s 自动关闭，不阻塞不堆积）----------------
struct NoticeArg { std::wstring ip; std::wstring cmd; };
static LRESULT CALLBACK NoticeWndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_TIMER:
        KillTimer(h, 1);
        DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static DWORD WINAPI ShellNoticeThread(LPVOID param) {
    NoticeArg* a = (NoticeArg*)param;
    WNDCLASSW wc{};
    wc.lpfnWndProc = NoticeWndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"PerlucidRemoteNotice";
    RegisterClassW(&wc);
    wchar_t msg[1024];
    _snwprintf(msg, 1023, L"⚠ Remote shell notice\n\nHost %s is running a command line on this machine:\n%s\n\n(closes automatically in 15 seconds)",
               a->ip.c_str(), a->cmd.c_str());
    delete a;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    // 标题避开 "Perlucid 远控" 子串（activate 按 substring 匹配，撞名会激活错窗口）
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, L"PerlucidRemoteNotice", L"Remote Shell Notice",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                work.left + 40, work.top + 40, 480, 220,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    HWND text = CreateWindowExW(0, L"STATIC", msg, WS_CHILD | WS_VISIBLE,
                                16, 14, 440, 150, hwnd, NULL, NULL, NULL);
    SendMessageW(text, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetTimer(hwnd, 1, 15000, NULL); // 15s 自毁，防止告示堆积
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// ---------------- 会话处理（认证 → 模式 → 命令循环）----------------
static void HandleSession(SOCKET sock, const std::string& ip) {
    EgRemoteAudit(g_auditPath, "connect " + ip);
    std::vector<BYTE> salt, hash;
    if (!LoadAuth(salt, hash)) {
        EgFrameSendText(sock, "ERR no password set on the controlled machine (run: perlucid set password \"****\")");
        EgRemoteAudit(g_auditPath, "auth rejected: no password set, " + ip);
        return;
    }
    // 1) 挑战：banner + salt + 32 字节随机 nonce
    BYTE nonce[32] = "";
    {
        HCRYPTPROV hp = 0;
        if (!CryptAcquireContextW(&hp, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return;
        CryptGenRandom(hp, 32, nonce);
        CryptReleaseContext(hp, 0);
    }
    std::string challenge = std::string(EG_REMOTE_BANNER) + " " + EgHexEncode(salt.data(), salt.size())
                          + " " + EgHexEncode(nonce, 32);
    if (!EgFrameSendText(sock, challenge)) return;
    // 2) 应答：T = SHA256(H || nonce)
    std::vector<char> reply;
    if (!EgFrameRecv(sock, reply) || reply.size() != 64) return;
    std::string replyHex(reply.data(), reply.size());
    std::vector<BYTE> cat(hash.begin(), hash.end());
    cat.insert(cat.end(), nonce, nonce + 32);
    BYTE expect[32] = "";
    if (!EgSha256(cat.data(), cat.size(), expect)) return;
    std::string expectHex = EgHexEncode(expect, 32);
    bool authOk = true;
    for (size_t i = 0; i < 64; i++)  // 恒时比较
        if ((replyHex[i] | 32) != (expectHex[i] | 32)) authOk = false;
    if (!authOk) {
        EgFrameSendText(sock, "ERR wrong password");
        EgRemoteAudit(g_auditPath, "auth FAILED " + ip);
        Sleep(300); // 轻微延迟，提高爆破成本
        return;
    }
    EgRemoteAudit(g_auditPath, "auth OK " + ip);
    // 3) 凭证到手 → 立刻拉起引擎（绿光弹出，被控者可见）
    {
        EgRequest ping{};
        ping.magic = EG_REQ_MAGIC;
        strncpy(ping.cmd, EG_CMD_PING, 23);
        std::string out; bool ok = false;
        SendToEngine(ping, out, ok);
    }
    // 4) 会话模式
    std::vector<char> modeFrame;
    if (!EgFrameRecv(sock, modeFrame)) return;
    std::string mode(modeFrame.data(), modeFrame.size());
    if (mode == "shell") {
        if (!g_shell) {
            EgFrameSendText(sock, "ERR shell not enabled on the controlled machine (daemon must run with --shell)");
            EgRemoteAudit(g_auditPath, "shell denied (disabled) " + ip);
            return;
        }
        EgFrameSendText(sock, "OK shell");
    }
    else if (mode == "auto") EgFrameSendText(sock, "OK auto");
    else { EgFrameSendText(sock, "ERR unknown mode"); return; }
    // 5) 注册会话（共享告示窗口据此显示状态/结束控制）
    SessionCtx* ctx = new SessionCtx();
    ctx->sock = sock;
    int wn = MultiByteToWideChar(CP_UTF8, 0, ip.c_str(), -1, NULL, 0);
    ctx->ip.resize(wn);
    MultiByteToWideChar(CP_UTF8, 0, ip.c_str(), -1, &ctx->ip[0], wn);
    ctx->modeText = (mode == "shell") ? L"shell" : L"observe/control screen";
    ctx->stopRequest = CreateEventW(NULL, TRUE, FALSE, NULL);
    ctx->shellJob = NULL;
    EnterCriticalSection(&g_sessionsCS);
    g_sessions.push_back(ctx);
    LeaveCriticalSection(&g_sessionsCS);
    if (IsIconic(g_uiWnd)) ShowWindow(g_uiWnd, SW_RESTORE); // 最小化则还原
    ShowWindow(g_uiWnd, SW_SHOWNOACTIVATE); // 有会话即恢复显示（知情告示），不抢被控者焦点
    FLASHWINFO fw{};
    fw.cbSize = sizeof(fw);
    fw.hwnd = g_uiWnd;
    fw.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;
    fw.uCount = 0;
    FlashWindowEx(&fw); // 任务栏持续闪烁直到被控者点击，确保注意到结束控制入口
    EgRemoteAudit(g_auditPath, "session start " + ip + " mode=" + mode);
    // 6) 命令循环
    bool firstShell = true;
    for (;;) {
        if (WaitForSingleObject(ctx->stopRequest, 0) == WAIT_OBJECT_0) {
            EgFrameSendText(sock, "\x01" "[controlled machine] control ended by the local user");
            EgRemoteAudit(g_auditPath, "session killed by user " + ip);
            break;
        }
        std::vector<char> frame;
        if (!EgFrameRecv(sock, frame)) break; // 客户端断开
        if (mode == "auto") {
            if (frame.size() != sizeof(EgRequest)) {
                EgFrameSendText(sock, "\x01" "bad frame size"); break;
            }
            EgRequest req{};
            memcpy(&req, frame.data(), sizeof(req));
            if (req.magic != EG_REQ_MAGIC) { EgFrameSendText(sock, "\x01" "bad magic"); break; }
            // AI 对话框：远控会话的 telluser 不转发引擎（避免弹出第二个 GUI 窗口），
            // 直接显示在常驻共享告示窗口（消息跨会话留存）
            if (strcmp(req.cmd, EG_CMD_TELLUSER) == 0) {
                EgRemoteAudit(g_auditPath, std::string("control telluser ") + ip);
                int n = MultiByteToWideChar(CP_UTF8, 0, req.extra, -1, NULL, 0);
                wchar_t* w = new wchar_t[n > 0 ? n : 1];
                if (n > 0) MultiByteToWideChar(CP_UTF8, 0, req.extra, -1, w, n);
                PostMessageW(g_uiWnd, WM_APP + 1, (WPARAM)w, 0);
                EgFrameSendText(sock, "\x02" "[OK] shown in the shared notice window");
                continue;
            }
            int cls = EgRemoteClassify(req.cmd);
            if (cls < 0) {
                EgRemoteAudit(g_auditPath, "denied unknown cmd '" + std::string(req.cmd) + "' " + ip);
                EgFrameSendText(sock, "\x01" "unknown command");
                continue;
            }
            EgRemoteAudit(g_auditPath, std::string(EgRemoteClassName(cls)) + " " + req.cmd + " " + ip);
            std::string out; bool ok = false;
            if (!SendToEngine(req, out, ok)) {
                ok = false;
                out = "engine unreachable (remote forwarding failed)";
            }
            std::string payload;
            payload.push_back(ok ? '\x02' : '\x01'); // 0x02=ok 0x01=fail
            payload += out;
            EgFrameSend(sock, payload.data(), (uint32_t)payload.size());
        }
        else { // shell
            std::string cmd(frame.data(), frame.size());
            EgRemoteAudit(g_auditPath, "shell '" + cmd + "' " + ip);
            if (firstShell) {
                // 首条 shell 命令弹屏幕告示（非阻塞线程）
                NoticeArg* na = new NoticeArg();
                na->ip = ctx->ip;
                int cn = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, NULL, 0);
                na->cmd.resize(cn);
                MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, &na->cmd[0], cn);
                HANDLE nt = CreateThread(NULL, 0, ShellNoticeThread, na, 0, NULL);
                if (nt) CloseHandle(nt);
                firstShell = false;
            }
            std::string out; bool ok = false;
            RunShell(cmd, out, ok, &ctx->shellJob);
            ctx->shellJob = NULL;
            std::string payload;
            payload.push_back(ok ? '\x02' : '\x01');
            payload += out.empty() ? "(no output)" : out;
            EgFrameSend(sock, payload.data(), (uint32_t)payload.size());
        }
    }
    // 7) 会话收尾（未完成的 shell 整树终止；从活跃列表注销）
    if (ctx->shellJob) TerminateJobObject(ctx->shellJob, 1);
    EnterCriticalSection(&g_sessionsCS);
    for (size_t i = 0; i < g_sessions.size(); i++)
        if (g_sessions[i] == ctx) { g_sessions.erase(g_sessions.begin() + i); break; }
    LeaveCriticalSection(&g_sessionsCS);
    CloseHandle(ctx->stopRequest);
    delete ctx;
    shutdown(sock, SD_BOTH);
    EgRemoteAudit(g_auditPath, "session end " + ip);
}

// ---------------- UDP beacon 广播（每 5s，内网发现用）----------------
static DWORD WINAPI BeaconThread(LPVOID) {
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == INVALID_SOCKET) return 0;
    BOOL bcast = TRUE;
    setsockopt(udp, SOL_SOCKET, SO_BROADCAST, (const char*)&bcast, sizeof(bcast));
    wchar_t hostW[128] = L"";
    DWORD sz = 128;
    GetComputerNameW(hostW, &sz);
    int n = WideCharToMultiByte(CP_UTF8, 0, hostW, -1, NULL, 0, NULL, NULL);
    std::string host(n, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, hostW, -1, &host[0], n, NULL, NULL);
    if (!host.empty() && host.back() == '\0') host.pop_back();
    std::string beacon = std::string(EG_REMOTE_BANNER) + "|" + host
                       + "|" + std::to_string((unsigned)g_port)
                       + "|pw=1|shell=" + (g_shell ? "1" : "0");
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(EG_REMOTE_UDP_PORT);
    // --lan 才向全网广播；回环模式只通知本机（供本地 remote list 自测）
    const char* addrs[] = { "127.0.0.1", "255.255.255.255" };
    int count = g_lan ? 2 : 1;
    for (;;) {
        for (int i = 0; i < count; i++) {
            inet_pton(AF_INET, addrs[i], &dst.sin_addr);
            sendto(udp, beacon.data(), (int)beacon.size(), 0, (sockaddr*)&dst, sizeof(dst));
        }
        if (WaitForSingleObject(g_stopEvent, 5000) == WAIT_OBJECT_0) break;
    }
    closesocket(udp);
    return 0;
}

// ---------------- 会话线程入口 ----------------
struct SessionArg { SOCKET s; std::string ip; };
static DWORD WINAPI SessionThread(LPVOID p) {
    SessionArg* a = (SessionArg*)p;
    HandleSession(a->s, a->ip);
    closesocket(a->s);
    delete a;
    return 0;
}

// ---------------- 终端输出（GUI 子系统静默：OutW 写入无效句柄自动失败，不崩溃）----------------
static void OutW(const wchar_t* s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    std::string u(n, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, s, -1, &u[0], n, NULL, NULL);
    fputs(u.c_str(), stdout);
    fflush(stdout);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    // GUI 子系统 + 完全不 attach 控制台：Run 键/自启零黑窗，且不会随父任务的
    // console 关闭而被 CTRL_CLOSE_EVENT 终止（实测 attach 后 daemon 必死于任务退出）
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    // DPI-aware：控制窗/告示窗定位与引擎（aware）的 UIA 物理坐标全链路一致，
    // 避免 125% 缩放下"结束控制"按钮与引擎 clickat 物理坐标错位
    SetProcessDPIAware();
    WSAData wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    // 路径
    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_dir, L'\\');
    if (slash) *slash = 0;
    _snwprintf(g_authPath, MAX_PATH - 1, L"%s\\auth.dat", g_dir);
    _snwprintf(g_auditPath, MAX_PATH - 1, L"%s\\audit.log", g_dir);
    // 参数
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--lan") g_lan = true;
        else if (a == L"--shell") g_shell = true;
        else if (a == L"--port" && i + 1 < argc) g_port = (WORD)_wtoi(argv[++i]);
        else if (a == L"--stop") {
            HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\PerlucidRemoteExit");
            if (ev) {
                SetEvent(ev); CloseHandle(ev);
                OutW(L"[OK] remote daemon exit requested\n");
                return 0;
            }
            OutW(L"[ERROR] no running remote daemon found\n");
            return 1;
        }
        else if (a == L"--help" || a == L"-h") {
            OutW(L"perlucid_remote.exe [--lan] [--port N] [--shell] [--stop]\n");
            OutW(L"  --lan    bind 0.0.0.0 for LAN access (default 127.0.0.1 only)\n");
            OutW(L"  --shell  allow shell sessions (disabled by default)\n");
            OutW(L"  --stop   ask the running daemon to exit\n");
            return 0;
        }
    }
    // 单实例
    g_instMutex = CreateMutexW(NULL, TRUE, L"Local\\PerlucidRemoteMutex");
    if (!g_instMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        OutW(L"[ERROR] remote daemon is already running\n");
        return 1;
    }
    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, L"Local\\PerlucidRemoteExit");
    // 共享告示窗口（唯一 GUI：状态 + AI 对话框 + 结束控制）——daemon 生命周期内常驻
    InitializeCriticalSection(&g_sessionsCS);
    HANDLE uiThr = CreateThread(NULL, 0, RemoteUIThread, NULL, 0, NULL);
    if (uiThr) CloseHandle(uiThr);
    // 密码就绪检查（未设密码不启动监听——观察/操控/shell 三档全要密码）
    std::vector<BYTE> salt, hash;
    if (!LoadAuth(salt, hash)) {
        Die("Remote control requires a password first.\n\nRun in a terminal: perlucid set password \"****\"\nThen restart the daemon.");
        return 1;
    }
    // TCP 监听
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(g_port);
    addr.sin_addr.s_addr = g_lan ? INADDR_ANY : htonl(INADDR_LOOPBACK);
    if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) != 0) {
        char msg[128];
        _snprintf(msg, 127, "TCP port %u bind failed (WSA error %d)", (unsigned)g_port, WSAGetLastError());
        Die(msg);
        return 1;
    }
    listen(listenSock, 8);
    CreateThread(NULL, 0, BeaconThread, NULL, 0, NULL);
    {
        char line[160];
        _snprintf(line, 159, "daemon start port=%u lan=%d shell=%d",
                  (unsigned)g_port, g_lan ? 1 : 0, g_shell ? 1 : 0);
        EgRemoteAudit(g_auditPath, line);
    }
    {
        wchar_t info[200];
        _snwprintf(info, 199, L"[INFO] remote daemon running: TCP %hs:%u%s%s\n",
                   g_lan ? "0.0.0.0" : "127.0.0.1", (unsigned)g_port,
                   g_lan ? L" (LAN reachable, UDP 3778 beacon broadcasting)" : L"",
                   g_shell ? L" shell=on" : L" shell=off");
        OutW(info);
    }
    // 接受循环（select 1s 超时轮询退出事件）
    int hbN = 0;
    for (;;) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(listenSock, &rs);
        timeval tv{ 1, 0 };
        int n = select(0, &rs, NULL, NULL, &tv);
        if (n > 0) {
            sockaddr_in cli{}; int clen = sizeof(cli);
            SOCKET s = accept(listenSock, (sockaddr*)&cli, &clen);
            if (s != INVALID_SOCKET) {
                char ip[64] = "";
                InetNtopA(AF_INET, &cli.sin_addr, ip, 63);
                SessionArg* a = new SessionArg{ s, ip };
                CreateThread(NULL, 0, SessionThread, a, 0, NULL);
            }
        }
        if (WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0) break;
    }
    EgRemoteAudit(g_auditPath, "daemon stop");
    OutW(L"[OK] remote daemon has exited\n");
    WSACleanup();
    return 0;
}
