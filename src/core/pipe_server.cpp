// 命名管道服务循环：接收 CLI 请求 → 调用引擎 → 返回结果
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>
#include <stdio.h>
#include <vector>
#include "perlucid_ipc.h"
#include "uia_engine.h"
#include "overlay.h"
#include "telluser.h"
#include "cdp_client.h"

// DLL 导出：阻塞式运行管道服务（engine.exe 调用；idleHidden=1 时 overlay 待机隐藏，首条命令唤醒）
extern "C" __declspec(dllexport) void EgRunPipeServer(int idleHidden);

static bool ReadFull(HANDLE h, void* buf, DWORD len) {
    DWORD got = 0;
    char* p = (char*)buf;
    while (got < len) {
        DWORD rd = 0;
        if (!ReadFile(h, p + got, len - got, &rd, NULL) || rd == 0) return false;
        got += rd;
    }
    return true;
}
static bool WriteFull(HANDLE h, const void* buf, DWORD len) {
    DWORD done = 0;
    const char* p = (const char*)buf;
    while (done < len) {
        DWORD wr = 0;
        if (!WriteFile(h, p + done, len - done, &wr, NULL)) return false;
        done += wr;
    }
    return true;
}

// restart：先拉起守护子进程（等待本进程退出后重启引擎），再延迟自杀
// 热替换链路：perlucid restart → watcher 就位 → 引擎退出 → watcher 拉起新引擎加载新 core.dll
static DWORD WINAPI RestartThread(LPVOID) {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t cmd[MAX_PATH + 32];
    _snwprintf(cmd, MAX_PATH + 31, L"\"%s\" --watch %lu", exe, GetCurrentProcessId());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi))
        EgLog("restart: spawn watcher failed %lu", GetLastError());
    else {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    Sleep(400);
    EgLog("engine exiting for core.dll hot-swap");
    ExitProcess(0);
    return 0;
}

static DWORD WINAPI StopThread(LPVOID); // stop 优雅退出（定义在文件后部）

static void Dispatch(const EgRequest& req, std::string& out, bool& ok) {
    ok = true;
    std::string path = req.path;
    if (path.empty()) path = "~";
    EgLog("req cmd=%s path=%s arg1=%s", req.cmd, path.c_str(), req.arg1);
    if (strcmp(req.cmd, EG_CMD_PING) == 0) { out = "pong perlucid engine"; return; }
    // 待机隐藏模式：ping（探活）与 stop（退出）之外的任何命令都唤醒 overlay
    if (strcmp(req.cmd, EG_CMD_STOP) != 0) OverlayWake();
    if (strcmp(req.cmd, EG_CMD_WINDOWS) == 0)  { ok = EgCmdWindows(path, req.json != 0, out);  return; }
    if (strcmp(req.cmd, EG_CMD_CHILDREN) == 0) { ok = EgCmdChildren(path, req.arg1, req.json != 0, out); return; }
    if (strcmp(req.cmd, EG_CMD_ACTIVATE) == 0) {
        if (strcmp(req.arg1, "~") == 0) { out = "desktop root (explorer.exe)"; return; }
        ok = EgCmdActivate(path, req.arg1, out); return;
    }
    if (strcmp(req.cmd, EG_CMD_FRONT) == 0)    { ok = EgCmdFront(path, req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_SNAP) == 0)     { ok = EgCmdSnap(path, req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_CLICK) == 0)    { ok = EgCmdClick(path, req.arg1, req.arg2, req.mouse != 0, out); return; }
    if (strcmp(req.cmd, EG_CMD_DRAG) == 0)     { ok = EgCmdDrag(path, req.arg1, req.x, req.y, req.mouse != 0, out); return; }
    if (strcmp(req.cmd, EG_CMD_DRAGAT) == 0)   { ok = EgCmdDragAt(req.x, req.y, req.a, req.b, out); return; }
    if (strcmp(req.cmd, EG_CMD_GETTEXT) == 0)  { ok = EgCmdGetText(path, req.arg1, req.a, req.b, out); return; }
    if (strcmp(req.cmd, EG_CMD_IMAGES) == 0)   { ok = EgCmdImages(path, out); return; }
    if (strcmp(req.cmd, EG_CMD_GETIMG) == 0)   { ok = EgCmdGetImage(path, req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_SEND) == 0)     { ok = EgCmdSend(path, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_SENDPOST) == 0) { ok = EgCmdSendPost(path, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_SETVAL) == 0)   { ok = EgCmdSetValue(path, req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CLICKAT) == 0)  { ok = EgCmdClickAt(req.x, req.y, req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_TREE) == 0)     { ok = EgCmdTree(path, req.arg1, req.json != 0, out); return; }
    if (strcmp(req.cmd, EG_CMD_MOVE) == 0)     { ok = EgCmdMouseMove(req.x, req.y, out); return; }
    if (strcmp(req.cmd, EG_CMD_SCROLL) == 0)   { ok = EgCmdScroll(path, req.arg1, req.arg2, req.a, req.mouse != 0, out); return; }
    if (strcmp(req.cmd, EG_CMD_JS) == 0)       { ok = EgCmdJs(path, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDP) == 0)      { ok = EgCmdCdp(req.arg1, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPF) == 0)     { ok = EgCmdCdpFile(req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPSHOT) == 0)  { ok = EgCmdCdpShot(req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPCLICK) == 0) { ok = EgCmdCdpClick(req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPDRAG) == 0)  { ok = EgCmdCdpDrag(req.arg1, req.arg2, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPTYPE) == 0)  { ok = EgCmdCdpType(req.extra, req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPFIND) == 0)  { ok = EgCmdCdpFind(req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPTEXT) == 0)  { ok = EgCmdCdpText(req.arg1, req.arg2, out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPTABS) == 0)  { ok = EgCmdCdpTabs(out); return; }
    if (strcmp(req.cmd, EG_CMD_CDPACT) == 0)   { ok = EgCmdCdpActivate(req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_TELLUSER) == 0) { ok = EgCmdTellUser(req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_MODLIST) == 0)  { ok = EgCmdModList(out); return; }
    if (strcmp(req.cmd, EG_CMD_MODEXEC) == 0)  { ok = EgCmdModExec(req.arg1, req.extra, out); return; }
    if (strcmp(req.cmd, EG_CMD_WAITFOR) == 0)  { ok = EgCmdWaitFor(path, req.arg1, req.a, out); return; }
    if (strcmp(req.cmd, EG_CMD_FIND) == 0)     { ok = EgCmdFind(req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_WINMOVE) == 0)  { ok = EgCmdWinMove(req.arg1, req.x, req.y, out); return; }
    if (strcmp(req.cmd, EG_CMD_WINRESIZE) == 0){ ok = EgCmdWinResize(req.arg1, req.a, req.b, out); return; }
    if (strcmp(req.cmd, EG_CMD_WINMIN) == 0)   { ok = EgCmdWinMin(req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_WINRESTORE) == 0){ ok = EgCmdWinRestore(req.arg1, out); return; }
    if (strcmp(req.cmd, EG_CMD_STOP) == 0)     { out = "[OK] engine shutting down (fade out)"; CreateThread(NULL, 0, StopThread, NULL, 0, NULL); return; }
    if (strcmp(req.cmd, EG_CMD_RESTART) == 0)  { out = "[OK] engine restarting, watchdog will reload core.dll"; CreateThread(NULL, 0, RestartThread, NULL, 0, NULL); return; }
    ok = false; out = "unknown command";
}

static void HandleClient(HANDLE pipe) {
    EgRequest req{};
    if (!ReadFull(pipe, &req, sizeof(req)) || req.magic != EG_REQ_MAGIC) return;
    std::string out;
    bool ok = false;
    Dispatch(req, out, ok);
    EgRespHdr hdr{};
    hdr.magic = EG_RSP_MAGIC;
    hdr.ok = ok ? 1 : 0;
    hdr.len = (uint32_t)out.size();
    WriteFull(pipe, &hdr, sizeof(hdr));
    if (hdr.len) WriteFull(pipe, out.data(), hdr.len);
    FlushFileBuffers(pipe);
}

// stop：绿光/横幅/光标渐隐（~450ms）后进程退出
static DWORD WINAPI StopThread(LPVOID) {
    EgLog("stop: thread entered");
    OverlayFadeOut();
    EgLog("stop: fade done, exiting");
    ExitProcess(0);
    return 0;
}

void EgRunPipeServer(int idleHidden) {
    // 防多实例：同会话只允许一个引擎（Local\ 互斥体按会话隔离，引擎为用户态进程）
    HANDLE instMutex = CreateMutexW(NULL, TRUE, L"Local\\PerlucidEngineMutex");
    if (!instMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (instMutex) CloseHandle(instMutex);
        EgLog("EgRunPipeServer: another engine instance is running, exit");
        return;
    }
    if (!EgEngineInit()) {
        EgLog("EgRunPipeServer: engine init failed");
        ReleaseMutex(instMutex);
        CloseHandle(instMutex);
        return;
    }
    if (idleHidden) OverlaySetIdleHidden(); // 必须在 OverlayStart 前置位
    OverlayStart(); // 装饰光标（常驻）+ 绿色屏幕光晕（idleHidden 时待机不显示）
    TellUserStart(); // agent→用户 markdown 消息窗口
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    // 管道 ACL：仅限当前用户（引擎已降权为用户进程，收窄 LPE 面）
    {
        std::wstring sddl = L"D:(A;;GA;;;";
        HANDLE tok = NULL;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
            DWORD len = 0;
            GetTokenInformation(tok, TokenUser, NULL, 0, &len);
            if (len) {
                std::vector<BYTE> buf(len);
                if (GetTokenInformation(tok, TokenUser, buf.data(), len, &len)) {
                    LPWSTR sidStr = NULL;
                    if (ConvertSidToStringSidW(((TOKEN_USER*)buf.data())->User.Sid, &sidStr)) {
                        sddl += sidStr;
                        LocalFree(sidStr);
                    }
                }
            }
            CloseHandle(tok);
        }
        sddl += L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                  &sa.lpSecurityDescriptor, NULL))
            // 兜底：SID 解析失败时退回全用户可写（可用性优先）
            ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;WD)", SDDL_REVISION_1,
                                                                 &sa.lpSecurityDescriptor, NULL);
    }
    EgLog("pipe server starting");
    for (;;) {
        HANDLE pipe = CreateNamedPipeW(EG_PIPE_NAME,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, sizeof(EgRequest) + 64, 1 << 20, 0, &sa);
        if (pipe == INVALID_HANDLE_VALUE) { EgLog("CreateNamedPipe failed %lu", GetLastError()); Sleep(1000); continue; }
        BOOL connected = ConnectNamedPipe(pipe, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (connected) HandleClient(pipe);
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}
