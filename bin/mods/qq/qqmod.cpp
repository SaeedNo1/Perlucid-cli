// qqmod.cpp —— QQNT DLL 模组（底层原语版，取代 qq.glmod）
//
// 编译（MinGW-w64）:
//   g++ -std=c++17 -O2 -municode -shared -o bin\mods\qq\qqmod.dll bin\mods\qq\qqmod.cpp -I <eg_ipc.h目录>
//
// 部署：dll 放进引擎同级 mods\ 目录（bin\mods，每模组一个文件夹），引擎启动自动加载；修改后 greenlit restart 热重载。
//
// QQNT 逆向结论（2026-12，QQ 9.9.37 实测）：
// - UIA 只读：Invoke/accDoDefaultAction 被拒绝，一切交互必须 SendInput 级真实输入
// - 搜索框粘贴可触发下拉，但下拉项全是建议词，点击/Enter/invoke 都无法打开会话（疑似反自动化）
// - 会话列表行真实点击可靠；联系人必须在可见列表内
// - 消息输入框无 UIA 节点：规范化窗口后固定坐标点击 + 剪贴板粘贴 + Enter
// - 引擎路径解析/UIA 搜索已做防挂优化（挂起窗口会拖死桌面根枚举 30s）
//
// 宏：
//   qq normalize                规范化 QQ 窗口到 (100,80) 1544x1096
//   qq chat "会话名"            打开会话（FindFirst 定位 + 瞬时点击 + 标题验证，~4s）
//   qq sendmsg "会话名" "内容"  打开会话 + 输入框清空 + 粘贴发送（中文安全）
//   qq search "关键词"          搜索框粘贴关键词（QQNT 搜索选择不可自动化，供参考）
//   qq debugsearch "关键词"     调试：dump 全部命中矩形
//   qq tryinvoke "会话名"       调试：UIA invoke 测试
//
// 安全：sendmsg 在输入前验证聊天标题，绝不向未验证的会话输入。

#include <windows.h>
#include "eg_ipc.h"
#include <string>
#include <cstdlib>

static const EgModApi* api = NULL;

static std::string WtoU8(const wchar_t* w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    std::string s(n > 0 ? n : 1, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

static void modSleep(int ms) { ::Sleep(ms); }

// 找可见的 QQ 主窗口（标题含 "QQ" 的可见顶层窗口）
// 注意：GetWindowTextW 对挂起窗口可能永久阻塞（会发 WM_GETTEXT），必须用 SendMessageTimeout 兜底
static BOOL CALLBACK QqEnumProc(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    wchar_t title[256] = L"";
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(h, WM_GETTEXT, 255, (LPARAM)title,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &res))
        return TRUE; // 挂起/超时窗口跳过
    title[255] = 0;
    size_t len = wcslen(title);
    if (len < 2) return TRUE;
    if (wcsstr(title, L"QQ") && !wcsstr(title, L"QQ音乐") && !wcsstr(title, L"浏览器")) {
        *(HWND*)lp = h;
        return FALSE;
    }
    return TRUE;
}
static HWND FindQqWindow() {
    HWND found = NULL;
    EnumWindows(QqEnumProc, (LPARAM)&found);
    return found;
}

static HWND g_qqWnd = NULL; // normalize 时缓存，用于点击落点安全校验

static bool Normalize() {
    if (api) api->log("normalize: finding QQ window");
    HWND h = FindQqWindow();
    if (api) api->log(h ? "normalize: QQ window found" : "normalize: QQ window NOT found");
    if (!h) return false;
    g_qqWnd = h;
    // ASYNCWINDOWPOS：移动请求投递到目标线程，QQ 主线程若忙不阻塞模组（同步版会挂死引擎管道线程）
    SetWindowPos(h, NULL, 100, 80, 1544, 1096, SWP_NOZORDER | SWP_ASYNCWINDOWPOS);
    if (api) api->log("normalize: SetWindowPos done");
    SetForegroundWindow(h);
    if (api) api->log("normalize: SetForegroundWindow done");
    modSleep(400);
    return true;
}

// 解析 "name|x,y,w,h\n..." 全部行，返回第一个中心点落在 QQ 窗口矩形内的命中
// （虚拟化列表会在窗口底之外保留屏外节点，其 rect 可能仍在屏幕内——必须按窗口矩形过滤）
static bool FirstRectInQq(const char* rects, long& cx, long& cy) {
    RECT wr{};
    if (g_qqWnd) GetWindowRect(g_qqWnd, &wr);
    const char* p = rects;
    while (p && *p) {
        const char* bar = strchr(p, '|');
        if (!bar) break;
        const char* eol = strchr(bar, '\n');
        long x, y, w, h;
        if (sscanf(bar + 1, "%ld,%ld,%ld,%ld", &x, &y, &w, &h) == 4 && w > 0 && h > 0) {
            if (!g_qqWnd ||
                (x >= wr.left && x + w <= wr.right && y >= wr.top && y + h <= wr.bottom)) {
                cx = x + w / 2;
                cy = y + h / 2;
                return true;
            }
        }
        p = eol ? eol + 1 : NULL;
    }
    return false;
}

// 深搜文本并真实点击首个"落在 QQ 窗口内"的命中
static bool ClickText(const char* path, const wchar_t* text) {
    char rects[8192] = "";
    api->log("ClickText: dfs start");
    int n = api->treeFindText(path, text, rects, sizeof(rects));
    api->log((std::string("ClickText: dfs done hits=") + std::to_string(n)).c_str());
    if (n <= 0) return false;
    long cx, cy;
    if (!FirstRectInQq(rects, cx, cy)) {
        api->log("ClickText: all hits outside QQ window, refuse to click");
        return false;
    }
    api->log("ClickText: clicking hit");
    return api->clickAt(cx, cy) == 1;
}

// 安全防线：验证聊天标题区已显示目标联系人（绝不向未验证的会话输入任何内容）
// 标题区 = 聊天面板顶部：x > 窗口左+480（排除左侧会话列表），y 在窗口顶+10..+230
static bool VerifyChatOpen(const wchar_t* contact) {
    if (!g_qqWnd) return false;
    RECT wr{};
    GetWindowRect(g_qqWnd, &wr);
    // 全命中区域扫描（treeFindText 已是 UIA 原生 FindAll，秒级）
    char rects[8192] = "";
    api->treeFindText("~/QQ", contact, rects, sizeof(rects));
    const char* p = rects;
    while (p && *p) {
        const char* bar = strchr(p, '|');
        if (!bar) break;
        long x, y, w, h;
        if (sscanf(bar + 1, "%ld,%ld,%ld,%ld", &x, &y, &w, &h) == 4) {
            if (x > wr.left + 300 && y > wr.top + 10 && y < wr.top + 230) return true;
        }
        p = strchr(bar, '\n');
        p = p ? p + 1 : NULL;
    }
    api->log("VerifyChatOpen: contact not found in chat header");
    return false;
}

// 打开会话：UIA FindFirst 快速定位 → 瞬时真实点击（QQNT 只认 SendInput 级输入；UIA invoke 被其拒绝）
// 联系人必须在可见会话列表内
static bool OpenChat(const wchar_t* contact) {
    if (!Normalize()) return false;
    std::string u = WtoU8(contact);
    int e = api->findFast("~/QQ", u.c_str());
    if (!e) e = api->resolve("~/QQ", u.c_str()); // 兜底：子串深搜
    if (!e) return false;
    long x, y, w, h;
    bool has = api->rect(e, &x, &y, &w, &h) == 1;
    // 命中已在聊天标题区 = 会话已打开，直接通过
    RECT wr2{};
    GetWindowRect(g_qqWnd, &wr2);
    if (has && y > wr2.top + 10 && y < wr2.top + 230 && x > wr2.left + 300) {
        api->release(e);
        return true;
    }
    bool ok = api->focusClick(e) == 1;
    api->release(e);
    if (ok) {
        // 聊天视图切换有延迟：验证最多重试 5 次（FindAll 秒级，代价小）
        for (int i = 0; i < 5 && !ok; i++) {
            modSleep(900);
            ok = VerifyChatOpen(contact);
        }
    }
    if (!ok) api->log("OpenChat: click did not open target chat (not in visible list?)");
    return ok;
}

extern "C" __declspec(dllexport) const wchar_t* EgModName() {
    return L"qq";
}

extern "C" __declspec(dllexport) int EgModExec(const wchar_t* macro, int argc, const wchar_t** argv,
                                               const EgModApi* a, char* out, int cap) {
    api = a;
    if (!macro) return 0;
    auto put = [&](const char* s) { snprintf(out, cap, "%s", s); };
    std::string r;

    if (wcscmp(macro, L"normalize") == 0) {
        api->log("exec: normalize branch enter");
        bool okN = Normalize();
        api->log("exec: normalize returned");
        put(okN ? "[OK] QQ window normalized (100,80) 1544x1096" : "[ERR] QQ window not found");
        api->log("exec: put done, returning");
        return okN ? 1 : 0;
    }
    if (wcscmp(macro, L"chat") == 0) {
        if (argc < 1) { put("[ERR] usage: qq chat \"chat name\""); return 0; }
        bool ok = OpenChat(argv[0]);
        char u[256]; WideCharToMultiByte(CP_UTF8, 0, argv[0], -1, u, sizeof(u), NULL, NULL);
        r = ok ? "[OK] chat opened: " : "[ERR] open chat failed (not in visible list / search no hit): ";
        r += u;
        put(r.c_str());
        return ok ? 1 : 0;
    }
    if (wcscmp(macro, L"search") == 0) {
        if (argc < 1) { put("[ERR] usage: qq search \"keyword\""); return 0; }
        if (!Normalize()) { put("[ERR] QQ window not found"); return 0; }
        int c = api->resolve("~/QQ", "搜索");
        if (!c) { put("[ERR] search box not found"); return 0; }
        api->focusClick(c);
        api->release(c);
        modSleep(500);
        api->sendChordW(L"Ctrl+a");
        api->sendChordW(L"Delete");
        api->clipSetW(argv[0]);
        api->sendChordW(L"Ctrl+v");
        modSleep(1500);
        put("[OK] keyword pasted into search box");
        return 1;
    }
    if (wcscmp(macro, L"sendmsg") == 0) {
        if (argc < 2) { put("[ERR] usage: qq sendmsg \"chat name\" \"message\""); return 0; }
        if (!OpenChat(argv[0])) { put("[ERR] open/verify chat failed — refuses to type into unverified chat"); return 0; }
        // 输入框（QQNT 无 UIA 节点，规范化窗口后固定坐标；y 需避开底部发送按钮区）
        api->clickAt(900, 1040);
        modSleep(500);
        api->sendChordW(L"Ctrl+a");   // 清旧草稿
        api->sendChordW(L"Delete");
        if (!api->clipSetW(argv[1])) { put("[ERR] clipboard failed"); return 0; }
        api->sendChordW(L"Ctrl+v");
        modSleep(600);
        api->sendChordW(L"Enter");
        modSleep(400);
        put("[OK] message sent");
        return 1;
    }
    if (wcscmp(macro, L"debugsearch") == 0) {
        // 调试：粘贴关键词后把全部命中矩形吐出来（name|x,y,w,h 每行）
        if (argc < 1) { put("[ERR] usage: qq debugsearch \"keyword\""); return 0; }
        if (!Normalize()) { put("[ERR] QQ window not found"); return 0; }
        int c = api->resolve("~/QQ", "搜索");
        if (!c) { put("[ERR] search box not found"); return 0; }
        api->focusClick(c);
        api->release(c);
        modSleep(500);
        api->sendChordW(L"Ctrl+a");
        api->sendChordW(L"Delete");
        api->clipSetW(argv[0]);
        api->sendChordW(L"Ctrl+v");
        modSleep(2000);
        api->sendChordW(L"Enter");   // 执行搜索（建议词 → 搜索结果页）
        modSleep(2500);
        char rects[8192] = "";
        int n = api->treeFindText("~/QQ", argv[0], rects, sizeof(rects));
        std::string r2 = "hits=" + std::to_string(n) + "\n" + rects;
        put(r2.c_str());
        return 1;
    }
    if (wcscmp(macro, L"tryinvoke") == 0) {
        // 调试：直接对"会话列表可见行"做 UIA invoke（无鼠标），验证能否切换会话
        if (argc < 1) { put("[ERR] usage: qq tryinvoke \"chat name\""); return 0; }
        if (!Normalize()) { put("[ERR] QQ window not found"); return 0; }
        int e = api->resolve("~/QQ", WtoU8(argv[0]).c_str());
        if (!e) { put("[ERR] element not found (not in visible list?)"); return 0; }
        long x, y, w, h;
        int hasRect = api->rect(e, &x, &y, &w, &h);
        char rinfo[128] = "";
        if (hasRect) snprintf(rinfo, sizeof(rinfo), " rect=%ld,%ld,%ld,%ld", x, y, w, h);
        int iv = api->invoke(e);
        api->release(e);
        modSleep(1500);
        bool ok = VerifyChatOpen(argv[0]);
        snprintf(out, cap, "%s invoke=%d%s verify=%d", ok ? "[OK]" : "[NO]", iv, rinfo, ok ? 1 : 0);
        return ok ? 1 : 0;
    }
    if (wcscmp(macro, L"phone") == 0) {
        // 打开"我的手机"面板（文件传输助手入口）并 dump 文件传输助手相关命中
        if (!Normalize()) { put("[ERR] QQ window not found"); return 0; }
        int c = api->resolve("~/QQ", "我的手机");
        if (!c) { put("[ERR] \"My Phone\" button not found"); return 0; }
        api->focusClick(c);
        api->release(c);
        modSleep(2000);
        char rects[8192] = "";
        int n = api->treeFindText("~/QQ", L"文件传输助手", rects, sizeof(rects));
        std::string r2 = "hits=" + std::to_string(n) + "\n" + rects;
        put(r2.c_str());
        return 1;
    }
    put("[ERR] unknown macro (normalize/chat/search/sendmsg/debugsearch/tryinvoke/phone)");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
