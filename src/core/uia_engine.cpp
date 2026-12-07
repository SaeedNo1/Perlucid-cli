// Perlucid-core.dll UIA 引擎实现
// 支持 Win32 / Qt / WPF / Electron 等一切暴露 UIA 的框架
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <comdef.h>
#include <uiautomation.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdarg.h>
#include "perlucid_ipc.h"
#include "uia_engine.h"
#include "mouse.h"
#include "screen.h"
#include "overlay.h"

// ---------------- 编码工具 ----------------
std::string EgWideToUtf8(const wchar_t* w, int len) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, NULL, 0, NULL, NULL);
    std::string s(n, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, len, &s[0], n, NULL, NULL);
    if (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
std::wstring EgUtf8ToWide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ---------------- 日志 ----------------
static void EgLogV(const char* fmt, va_list ap) {
    char mod[MAX_PATH]; GetModuleFileNameA(NULL, mod, MAX_PATH);
    char* slash = strrchr(mod, '\\'); if (slash) *slash = 0;
    char path[MAX_PATH]; snprintf(path, MAX_PATH, "%s\\logs", mod);
    CreateDirectoryA(path, NULL);
    strncat(path, "\\engine.log", MAX_PATH - strlen(path) - 1);
    FILE* f = fopen(path, "ab");
    if (!f) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "[%04u-%02u-%02u %02u:%02u:%02u] ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    vfprintf(f, fmt, ap);
    fprintf(f, "\n");
    fclose(f);
}
void EgLog(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); EgLogV(fmt, ap); va_end(ap);
}

// ---------------- 引擎状态 ----------------
static IUIAutomation* g_uia = nullptr;
static IUIAutomationTreeWalker* g_walker = nullptr;
static IUIAutomationCacheRequest* g_findCache = nullptr; // 深搜专用属性缓存（惰性创建）

bool EgEngineInit() {
    if (g_uia) return true;
    // DPI-aware：UIA 矩形/物理坐标/SendInput 全部按物理像素工作。
    // 不声明的话（如系统缩放 125%）SendInput 绝对坐标会被系统二次缩放，clickat 落点系统性偏移
    SetProcessDPIAware();
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, (void**)&g_uia);
    if (FAILED(hr) || !g_uia) { EgLog("CoCreateInstance CUIAutomation failed hr=0x%08X", hr); return false; }
    g_uia->get_ControlViewWalker(&g_walker);
    EgLog("engine initialized");
    return true;
}
void EgEngineShutdown() {
    if (g_findCache) { g_findCache->Release(); g_findCache = nullptr; }
    if (g_walker) { g_walker->Release(); g_walker = nullptr; }
    if (g_uia)    { g_uia->Release();    g_uia = nullptr; }
}

// ---------------- 名称与匹配 ----------------
static std::wstring ElemDisplayName(IUIAutomationElement* el) {
    BSTR b = NULL;
    if (SUCCEEDED(el->get_CurrentName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CurrentAutomationId(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CurrentClassName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    return L"";
}
static std::wstring ElemTypeName(IUIAutomationElement* el) {
    CONTROLTYPEID ct = 0;
    el->get_CurrentControlType(&ct);
    switch (ct) {
    case UIA_ButtonControlTypeId:        return L"Button";
    case UIA_CalendarControlTypeId:      return L"Calendar";
    case UIA_CheckBoxControlTypeId:      return L"CheckBox";
    case UIA_ComboBoxControlTypeId:      return L"ComboBox";
    case UIA_EditControlTypeId:          return L"Edit";
    case UIA_HyperlinkControlTypeId:     return L"Hyperlink";
    case UIA_ImageControlTypeId:         return L"Image";
    case UIA_ListItemControlTypeId:      return L"ListItem";
    case UIA_ListControlTypeId:          return L"List";
    case UIA_MenuControlTypeId:          return L"Menu";
    case UIA_MenuBarControlTypeId:       return L"MenuBar";
    case UIA_MenuItemControlTypeId:      return L"MenuItem";
    case UIA_ProgressBarControlTypeId:   return L"ProgressBar";
    case UIA_RadioButtonControlTypeId:   return L"RadioButton";
    case UIA_ScrollBarControlTypeId:     return L"ScrollBar";
    case UIA_SliderControlTypeId:        return L"Slider";
    case UIA_SpinnerControlTypeId:       return L"Spinner";
    case UIA_StatusBarControlTypeId:     return L"StatusBar";
    case UIA_TabControlTypeId:           return L"Tab";
    case UIA_TabItemControlTypeId:       return L"TabItem";
    case UIA_TextControlTypeId:          return L"Text";
    case UIA_ToolBarControlTypeId:       return L"ToolBar";
    case UIA_ToolTipControlTypeId:       return L"ToolTip";
    case UIA_TreeControlTypeId:          return L"Tree";
    case UIA_TreeItemControlTypeId:      return L"TreeItem";
    case UIA_CustomControlTypeId:        return L"Custom";
    case UIA_GroupControlTypeId:         return L"Group";
    case UIA_WindowControlTypeId:        return L"Window";
    case UIA_PaneControlTypeId:          return L"Pane";
    case UIA_HeaderControlTypeId:        return L"Header";
    case UIA_TableControlTypeId:         return L"Table";
    case UIA_DocumentControlTypeId:      return L"Document";
    case UIA_DataItemControlTypeId:      return L"DataItem";
    default:                             return L"Control";
    }
}
static std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

// 缓存读取：配合 UIA CacheRequest 批量取回属性；未缓存时退回 Current，语义与 ElemDisplayName 一致
static std::wstring CachedDisplayName(IUIAutomationElement* el) {
    BSTR b = NULL;
    if (SUCCEEDED(el->get_CachedName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CachedAutomationId(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CachedClassName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CurrentName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CurrentAutomationId(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    if (SUCCEEDED(el->get_CurrentClassName(&b)) && b && *b) { std::wstring w(b); SysFreeString(b); return w; }
    if (b) SysFreeString(b);
    return L"";
}
static BOOL CachedIsControl(IUIAutomationElement* el) {
    BOOL b = FALSE;
    if (FAILED(el->get_CachedIsControlElement(&b))) el->get_CurrentIsControlElement(&b);
    return b;
}
// 深搜专用 CacheRequest：单次跨进程调用带回 Name/AutomationId/ClassName/IsControl，
// 遍历每节点从 ~5 次往返降到 ~2 次（大窗口全树深搜 30-60s -> 秒级）
static IUIAutomationCacheRequest* FindCache() {
    if (g_findCache) return g_findCache;
    if (FAILED(g_uia->CreateCacheRequest(&g_findCache)) || !g_findCache) return NULL;
    g_findCache->AddProperty(UIA_NamePropertyId);
    g_findCache->AddProperty(UIA_AutomationIdPropertyId);
    g_findCache->AddProperty(UIA_ClassNamePropertyId);
    g_findCache->AddProperty(UIA_IsControlElementPropertyId);
    return g_findCache;
}

// 枚举过滤（list windows / find / activate 共用）：返回 false 的窗口不进 UIA。
// 剔除对象：
// - 无响应窗口（IsHungAppWindow）与 DWM cloaked 窗口（挂起的 UWP 宿主，如 SearchHost）
// - 已知杂窗类：缩略图/监听/XAML 宿主岛——provider 假死时单次 UIA 调用阻塞 30-60s（实测）
// - 无标题杂窗（无匹配价值；任务栏/桌面等 shell 窗口除外）
static bool WindowListable(HWND hwnd, wchar_t* titleOut, int titleCap) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    if (IsHungAppWindow(hwnd)) return false;
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    wchar_t cls[64] = L"";
    RealGetWindowClassW(hwnd, cls, 63);
    static const wchar_t* junkPrefix[] = {
        L"ThumbnailDeviceHelperWnd", L"DummyDWMListenerWindow", L"XamlExplorerHostIslandWindow",
    };
    for (const wchar_t* jp : junkPrefix)
        if (wcsncmp(cls, jp, wcslen(jp)) == 0) return false;
    wchar_t title[256] = L"";
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(hwnd, WM_GETTEXT, 255, (LPARAM)title,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &res))
        return false; // 挂起/超时窗口跳过
    if (!title[0]) {
        static const wchar_t* keep[] = { L"Shell_TrayWnd", L"Progman", L"WorkerW" };
        bool isKeep = false;
        for (const wchar_t* kp : keep) if (wcscmp(cls, kp) == 0) { isKeep = true; break; }
        if (!isKeep) return false;
    }
    if (titleOut && titleCap > 0) {
        wcsncpy(titleOut, title, titleCap - 1);
        titleOut[titleCap - 1] = 0;
    }
    return true;
}

static bool NameMatch(IUIAutomationElement* el, const std::wstring& key) {
    std::wstring dn = Lower(CachedDisplayName(el));
    return dn.find(Lower(key)) != std::wstring::npos;
}
static BOOL IsControlElem(IUIAutomationElement* el) {
    BOOL b = FALSE; el->get_CurrentIsControlElement(&b); return b;
}
static EgRect ElemRect(IUIAutomationElement* el) {
    EgRect r = { 0,0,0,0 };
    RECT rc = { 0,0,0,0 };
    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc))) {
        r.left = rc.left; r.top = rc.top;
        r.right = rc.right; r.bottom = rc.bottom;
    }
    return r;
}
static HWND ElemHwnd(IUIAutomationElement* el) {
    UIA_HWND h = NULL;
    if (SUCCEEDED(el->get_CurrentNativeWindowHandle(&h)) && h) return (HWND)h;
    return NULL;
}

// ---------------- JSON 输出工具（--json） ----------------
static std::string JsonStr(const std::wstring& w) {
    std::wstring esc;
    for (wchar_t c : w) {
        switch (c) {
        case L'"':  esc += L"\\\""; break;
        case L'\\': esc += L"\\\\"; break;
        case L'\n': esc += L"\\n"; break;
        case L'\r': esc += L"\\r"; break;
        case L'\t': esc += L"\\t"; break;
        default:
            if (c < 0x20) { wchar_t b[8]; _snwprintf(b, 7, L"\\u%04x", c); esc += b; }
            else esc += c;
        }
    }
    return EgWideToUtf8(esc.c_str());
}
// windows/children 数组条目
static void JsonElem(std::string& out, IUIAutomationElement* el, bool first) {
    std::wstring name = ElemDisplayName(el);
    if (name.empty()) name = L"(no name)";
    EgRect r = ElemRect(el);
    char buf[128];
    snprintf(buf, sizeof buf, "%s{\"name\":\"", first ? "" : ",");
    out += buf;
    out += JsonStr(name);
    out += "\",\"type\":\"" + JsonStr(ElemTypeName(el)) + "\",\"rect\":[";
    snprintf(buf, sizeof buf, "%ld,%ld,%ld,%ld]", r.left, r.top, r.right, r.bottom);
    out += buf;
    if (ElemHwnd(el)) out += ",\"hwnd\":true";
    out += "}";
}

// 强制前台（多级策略），实现见文件后部
static void ForceForeground(HWND h, IUIAutomationElement* el);

// 从 el 向上找到最近的窗口元素（调用方拥有返回引用，找不到返回 NULL）
static IUIAutomationElement* FindWindowAncestor(IUIAutomationElement* el) {
    IUIAutomationElement* cur = el;
    for (int i = 0; i < 32 && cur; i++) {
        CONTROLTYPEID ct = 0; cur->get_CurrentControlType(&ct);
        if (ct == UIA_WindowControlTypeId || ct == UIA_DocumentControlTypeId) return cur;
        IUIAutomationElement* p = NULL;
        if (FAILED(g_walker->GetParentElement(cur, &p)) || !p) break;
        cur = p;
    }
    return NULL;
}

// 命中的是否为空 rect 的窗口（最小化/隐藏窗口应跳过，避免优先误匹配）
static bool IsEmptyWindow(IUIAutomationElement* el) {
    CONTROLTYPEID ct = 0; el->get_CurrentControlType(&ct);
    if (ct != UIA_WindowControlTypeId) return false;
    RECT r{};
    if (FAILED(el->get_CurrentBoundingRectangle(&r))) return true;
    return (r.right - r.left) <= 0 || (r.bottom - r.top) <= 0;
}

// ---------------- 路径解析 ----------------
// 用 TreeWalker 做浅层遍历
static IUIAutomationElement* WalkChildrenFind(IUIAutomationElement* parent, const std::wstring& key) {
    IUIAutomationElement* child = NULL;
    if (FAILED(g_walker->GetFirstChildElement(parent, &child)) || !child) return NULL;
    IUIAutomationElement* found = NULL;
    while (child) {
        if (IsControlElem(child) && NameMatch(child, key) && !IsEmptyWindow(child)) { found = child; break; }
        IUIAutomationElement* next = NULL;
        if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
        child->Release(); child = next;
    }
    if (child && !found) child->Release();
    return found;
}

// 深度优先搜索（限深度与节点数），返回第一个名称匹配的元素（调用方拥有引用）
// 优先返回屏幕可见实例：虚拟化列表（QQNT 会话列表等）会保留大量屏外缓冲节点，
// 同名元素第一命中常是屏外副本，点击会落在窗口外无效——先找可见者，找不到再退回首命中
static bool ElemOnScreen(IUIAutomationElement* el) {
    RECT r{};
    if (FAILED(el->get_CurrentBoundingRectangle(&r))) return false;
    if (r.right - r.left <= 0 || r.bottom - r.top <= 0) return false;
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return r.left < vx + vw && r.right > vx && r.top < vy + vh && r.bottom > vy;
}
static IUIAutomationElement* DfsFindRec(IUIAutomationElement* el, const std::wstring& key,
                                        int depth, int& visited, int maxNodes, DWORD deadline) {
    if (depth <= 0 || visited >= maxNodes || GetTickCount() >= deadline) return NULL;
    IUIAutomationCacheRequest* cache = FindCache();
    IUIAutomationElement* child = NULL;
    HRESULT hr = cache ? g_walker->GetFirstChildElementBuildCache(el, cache, &child)
                       : g_walker->GetFirstChildElement(el, &child);
    if (FAILED(hr) || !child) return NULL;
    IUIAutomationElement* result = NULL;
    IUIAutomationElement* fallback = NULL;
    while (child && visited < maxNodes && !result && GetTickCount() < deadline) {
        visited++;
        if (CachedIsControl(child) && NameMatch(child, key) && !IsEmptyWindow(child)) {
            if (ElemOnScreen(child)) { result = child; break; }
            if (!fallback) fallback = child; // 屏外副本：记为兜底，继续找可见实例
            IUIAutomationElement* next = NULL;
            HRESULT hrn = cache ? g_walker->GetNextSiblingElementBuildCache(child, cache, &next)
                                : g_walker->GetNextSiblingElement(child, &next);
            if (FAILED(hrn)) next = NULL;
            if (!fallback || child != fallback) child->Release();
            child = next;
            continue;
        }
        IUIAutomationElement* sub = DfsFindRec(child, key, depth - 1, visited, maxNodes, deadline);
        if (sub) { result = sub; }
        else {
            IUIAutomationElement* next = NULL;
            HRESULT hrn = cache ? g_walker->GetNextSiblingElementBuildCache(child, cache, &next)
                                : g_walker->GetNextSiblingElement(child, &next);
            if (FAILED(hrn)) next = NULL;
            child->Release();
            child = next;
        }
    }
    if (!result && fallback) return fallback; // 仅屏外副本命中：退回首命中（child==fallback 时引用转移）
    if (child && !result) child->Release(); // visited 达上限时清理
    return result; // 命中时 child/result 的引用转移给调用方
}

static IUIAutomationElement* DfsFind(IUIAutomationElement* root, const std::wstring& key, int maxNodes,
                                     DWORD budgetMs = 3000) {
    int visited = 0;
    // 时间预算：单个大窗口深搜最多 budgetMs，超时返回已得结果（防止设置 app 级别的巨树拖死调用方）
    // QQNT/Electron 深树：会话列表 Text 项在深度 12 层，10 会漏（QQ 适配实测）
    return DfsFindRec(root, key, 14, visited, maxNodes, GetTickCount() + budgetMs);
}

// ---- UIA 调用防挂死：worker 线程 + 超时放弃 ----
// 假死 provider（百度网盘实测）单次 ElementFromHandle 阻塞 ~60s（UIA 内部超时），
// 时间预算限制不了单次调用；worker 超时即放弃该窗口，worker 稍后自行结束
struct EgEfhCtx { HWND h; HRESULT hr; IUIAutomationElement* el; };
static DWORD WINAPI EgEfhWorker(LPVOID p) {
    EgEfhCtx* c = (EgEfhCtx*)p;
    HRESULT hr0 = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    c->hr = g_uia->ElementFromHandle(c->h, &c->el);
    if (SUCCEEDED(hr0)) CoUninitialize();
    return 0;
}
// 超时返回 false；命中超时时堆上下文留给 worker（主线程绝不再碰），避免悬垂写
static bool EgElementFromHandleTimed(HWND h, DWORD ms, IUIAutomationElement** out) {
    EgEfhCtx* c = new EgEfhCtx{ h, E_FAIL, NULL };
    HANDLE th = CreateThread(NULL, 0, EgEfhWorker, c, 0, NULL);
    if (!th) { delete c; return false; }
    DWORD w = WaitForSingleObject(th, ms);
    CloseHandle(th);
    if (w == WAIT_OBJECT_0) {
        bool ok = SUCCEEDED(c->hr) && c->el;
        if (ok) *out = c->el;
        delete c;
        return ok;
    }
    EgLog("uia: ElementFromHandle timeout %lu ms hwnd=%p, skipped", ms, (void*)h);
    return false; // 超时/等待失败：泄漏 ctx 给仍在运行的 worker
}

// 根级首段兜底：EnumWindows 逐窗口搜索（标题/UIA 名匹配 → 窗口内 DfsFind）。
// 绝不走桌面根的 UIA 子树遍历/FindFirst——单个假死 shell/XAML provider 的
// 一次调用就会阻塞 30-60s（实测），逐窗口才能隔离并受预算约束
static IUIAutomationElement* FindTopWindowDeep(const std::wstring& seg, DWORD totalBudgetMs = 8000) {
    std::vector<HWND> wins;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (WindowListable(hwnd, nullptr, 0))
            ((std::vector<HWND>*)lp)->push_back(hwnd);
        return TRUE;
    }, (LPARAM)&wins);
    DWORD deadline = GetTickCount() + totalBudgetMs;
    IUIAutomationElement* found = NULL;
    IUIAutomationElement* fallback = NULL;
    for (HWND h : wins) {
        if (GetTickCount() >= deadline) break;
        IUIAutomationElement* el = NULL;
        if (!EgElementFromHandleTimed(h, 1000, &el)) continue;
        IUIAutomationElement* hit = NULL;
        if (NameMatch(el, seg) && !IsEmptyWindow(el)) {
            hit = el; // 引用转移给 hit
        }
        else {
            hit = DfsFind(el, seg, 5000, 2000);
            el->Release();
        }
        if (hit) {
            if (!IsEmptyWindow(hit)) { found = hit; break; }
            if (!fallback) fallback = hit; // 屏外/最小化命中记为兜底
            else hit->Release();
        }
    }
    if (found) {
        if (fallback) fallback->Release();
        return found;
    }
    return fallback;
}

static IUIAutomationElement* ResolveSegment(IUIAutomationElement* cur, const std::wstring& seg) {
    if (!cur || seg.empty()) { if (cur) cur->Release(); return NULL; }
    // 快路径：UIA 原生 FindFirst（Children 域，精确名，忽略大小写）
    // 桌面根枚举会碰到挂起窗口（UIA 对挂起 provider 阻塞 ~30s，QQ 适配实测），
    // 原生条件搜索把遍历交给 UIA 核心，毫秒级且不被单个挂起窗口拖死
    {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(seg.c_str());
        IUIAutomationCondition* cond = NULL;
        IUIAutomationCondition* condIC = NULL;
        HRESULT hr = g_uia->CreatePropertyCondition(UIA_NamePropertyId, v, &cond);
        if (SUCCEEDED(hr) && cond)
            g_uia->CreatePropertyConditionEx(UIA_NamePropertyId, v,
                                             PropertyConditionFlags_IgnoreCase, &condIC);
        VariantClear(&v);
        IUIAutomationElement* f = NULL;
        if (condIC) {
            cur->FindFirst(TreeScope_Children, condIC, &f);
            condIC->Release();
        }
        else if (cond) {
            cur->FindFirst(TreeScope_Children, cond, &f);
        }
        if (cond) cond->Release();
        if (f) return f;
    }
    IUIAutomationElement* r = WalkChildrenFind(cur, seg);
    if (r) return r;
    // 从根解析窗口段时限制搜索范围，避免全桌面 DFS 过重
    int cap = 5000;
    CONTROLTYPEID ct = 0; cur->get_CurrentControlType(&ct);
    if (ct == 0) cap = 5000; // 根桌面
    return DfsFind(cur, seg, cap);
}

// 顶层窗口快速定位：EnumWindows + 防挂标题匹配（挂起窗口 300ms 跳过，不拖死 UIA 枚举）
static IUIAutomationElement* FindTopWindowFast(const std::wstring& seg) {
    struct Ctx { const std::wstring* seg; HWND h; } ctx{ &seg, NULL };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t title[256] = L"";
        if (!WindowListable(hwnd, title, 256)) return TRUE; // 与 list windows/find 同口径
        if (wcsstr(title, c->seg->c_str())) { c->h = hwnd; return FALSE; }
        return TRUE;
    }, (LPARAM)&ctx);
    if (!ctx.h) return NULL;
    IUIAutomationElement* el = NULL;
    if (!EgElementFromHandleTimed(ctx.h, 1000, &el)) return NULL;
    return el;
}

void* EgResolvePathUtf8(const std::string& pathUtf8, std::string& err) {
    if (!g_uia) { err = "engine not initialized"; return NULL; }
    std::wstring path = EgUtf8ToWide(pathUtf8);
    // 去掉前导 ~/
    size_t pos = 0;
    if (!path.empty() && path[0] == L'~') pos = 1;
    if (pos < path.size() && path[pos] == L'/') pos++;
    std::vector<std::wstring> segs;
    std::wstring cur;
    for (size_t i = pos; i <= path.size(); i++) {
        wchar_t c = (i < path.size()) ? path[i] : L'/';
        if (c == L'/' || i == path.size()) {
            if (!cur.empty()) { segs.push_back(cur); cur.clear(); }
            if (i == path.size()) break;
        }
        else cur += c;
    }
    IUIAutomationElement* root = NULL;
    if (FAILED(g_uia->GetRootElement(&root)) || !root) { err = "cannot get desktop root"; return NULL; }
    if (segs.empty()) return root; // "~" 即桌面根（explorer）
    IUIAutomationElement* curEl = root;
    bool firstSeg = true;
    for (auto& seg : segs) {
        IUIAutomationElement* next = NULL;
        bool rootSeg = firstSeg && curEl == root;
        if (rootSeg) {
            // 首段 = 顶层窗口：走 EnumWindows 防挂匹配（桌面根直接子枚举会被挂起窗口拖死 ~30s）
            next = FindTopWindowFast(seg);
            if (!next) next = FindTopWindowDeep(seg); // 逐窗口兜底，绝不碰桌面根 UIA 子树
        }
        else {
            next = ResolveSegment(curEl, seg);
        }
        firstSeg = false;
        if (curEl != root) curEl->Release();
        if (!next) {
            err = EgWideToUtf8((L"element not found: " + seg).c_str());
            root->Release();
            return NULL;
        }
        curEl = next;
    }
    root->Release();
    return curEl;
}

// ---------------- 列表输出 ----------------
static void AppendListLine(std::string& out, int idx, IUIAutomationElement* el) {
    wchar_t line[1024];
    EgRect r = ElemRect(el);
    std::wstring name = ElemDisplayName(el);
    if (name.empty()) name = L"(no name)";
    std::wstring type = ElemTypeName(el);
    HWND h = ElemHwnd(el);
    _snwprintf(line, 1023, L"[%d] %s | %s | (%ld,%ld)-(%ld,%ld)%s",
               idx, type.c_str(), name.c_str(), r.left, r.top, r.right, r.bottom,
               h ? L" | hwnd" : L"");
    out += EgWideToUtf8(line);
    out += "\r\n";
}

// 顶层窗口列表：Win32 EnumWindows 为准（与 activate/find 同口径）。
// 旧实现走 UIA 桌面子树枚举，会漏提权 owned dialog（如"系统属性"），且可能被挂起窗口拖死 ~30s
static bool ListTopWindows(bool json, std::string& out) {
    std::vector<HWND> wins;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (WindowListable(hwnd, nullptr, 0))
            ((std::vector<HWND>*)lp)->push_back(hwnd);
        return TRUE;
    }, (LPARAM)&wins);
    out.clear();
    int idx = 0;
    if (json) out = "[";
    for (HWND h : wins) {
        IUIAutomationElement* el = NULL;
        if (!EgElementFromHandleTimed(h, 1000, &el)) continue;
        if (json) JsonElem(out, el, idx == 0);
        else AppendListLine(out, idx, el);
        idx++;
        el->Release();
    }
    if (json) out += idx ? "]" : "[]";
    if (out.empty()) out = "(no windows)";
    return true;
}

bool EgCmdWindows(const std::string& path, bool json, std::string& out) {
    // 根桌面路径（~）直接走 EnumWindows 口径；子路径仍解析后列子元素
    if (path.empty() || path == "~" || path == "~/") return ListTopWindows(json, out);
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    if (!el) { out = err; return false; }
    out.clear();
    IUIAutomationElement* child = NULL;
    int idx = 0;
    if (json) out = "[";
    if (SUCCEEDED(g_walker->GetFirstChildElement(el, &child)) && child) {
        while (child) {
            BOOL ctrl = IsControlElem(child);
            CONTROLTYPEID ct = 0; child->get_CurrentControlType(&ct);
            if (ctrl && (ct == UIA_WindowControlTypeId || ct == UIA_PaneControlTypeId)) {
                if (json) JsonElem(out, child, idx == 0);
                else AppendListLine(out, idx, child);
                idx++;
            }
            IUIAutomationElement* next = NULL;
            if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
            child->Release(); child = next;
        }
    }
    el->Release();
    if (json) out += idx ? "]" : "[]";
    if (out.empty()) out = "(no windows)";
    return true;
}

// 子元素枚举防挂死：walk 放进 worker（2s 超时放弃）——假死 provider 单次
// GetFirstChildElement/GetNextSibling 就会阻塞 ~60s（百度网盘/夸克实测），
// 时间预算限制不了单次调用；超时丢弃结果（buffer 泄漏给 worker，绝不再碰）
struct ChildrenWalkCtx {
    IUIAutomationElement* el;
    bool json;
    int idx;
    std::string* out; // 仅收条目，不含 json 方括号
    HANDLE done;
};
static DWORD WINAPI ChildrenWalkWorker(LPVOID p) {
    ChildrenWalkCtx* c = (ChildrenWalkCtx*)p;
    IUIAutomationElement* child = NULL;
    if (SUCCEEDED(g_walker->GetFirstChildElement(c->el, &child)) && child) {
        while (child) {
            if (IsControlElem(child)) {
                if (c->json) JsonElem(*c->out, child, c->idx == 0);
                else AppendListLine(*c->out, c->idx, child);
                c->idx++;
            }
            IUIAutomationElement* next = NULL;
            if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
            child->Release(); child = next;
        }
    }
    SetEvent(c->done);
    return 0;
}

bool EgCmdChildren(const std::string& path, const std::string& name, bool json, std::string& out) {
    // 单命令模式支持目标名：list element "窗口名" / "~/窗口/子" 等价于先 activate
    std::string p = path;
    if (!name.empty()) {
        if (name[0] == '~') p = name;
        else if (p == "~" || p.empty()) p = "~/" + name;
        else p += "/" + name;
    }
    // 根桌面：改走 EnumWindows 口径（UIA 桌面子树遍历会踩假死 provider，单次阻塞 60s）
    if (p.empty() || p == "~" || p == "~/") return ListTopWindows(json, out);
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(p, err);
    if (!el) { out = err; return false; }
    ChildrenWalkCtx* ctx = new ChildrenWalkCtx{ el, json, 0, new std::string(),
                                                CreateEventW(NULL, TRUE, FALSE, NULL) };
    HANDLE th = CreateThread(NULL, 0, ChildrenWalkWorker, ctx, 0, NULL);
    if (!th) { // 极罕见：线程创建失败，退回同步 walk（可用性优先）
        ctx->done = NULL;
        ChildrenWalkWorker(ctx);
        CloseHandle(ctx->done);
        bool ok = true;
        out = *ctx->out;
        int idx = ctx->idx;
        if (json) out = "[" + out + (idx ? "]" : "]");
        if (out.empty()) out = "(no child elements)";
        delete ctx->out; delete ctx;
        el->Release();
        return ok;
    }
    DWORD w = WaitForSingleObject(th, 2000);
    CloseHandle(th);
    if (w != WAIT_OBJECT_0) {
        // 超时：worker/ctx/el/out 全部留给 worker，主线程立刻返回明确错误
        out = "children walk timed out (2s): UIA provider unresponsive on this element";
        return false;
    }
    out = *ctx->out;
    int idx = ctx->idx;
    if (json) out = "[" + out + (idx ? "]" : "]");
    if (out.empty()) out = "(no child elements)";
    CloseHandle(ctx->done);
    delete ctx->out; delete ctx;
    el->Release();
    return true;
}

bool EgCmdActivate(const std::string& path, const std::string& name, std::string& out) {
    // 返回解析到的元素显示名，CLI 用来维护路径
    std::string newPath = path;
    if (newPath == "~") newPath = "~/" + name;
    else newPath += "/" + name;
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(newPath, err);
    if (!el) { out = err; return false; }
    std::wstring dn = ElemDisplayName(el);
    out = EgWideToUtf8(dn.c_str());
    if (out.empty()) out = name;
    EgRect r = ElemRect(el);
    char extra[128]; snprintf(extra, 128, "\r\nrect: (%ld,%ld)-(%ld,%ld)", r.left, r.top, r.right, r.bottom);
    out += extra;
    el->Release();
    return true;
}

bool EgCmdFront(const std::string& path, const std::string& name, std::string& out) {
    std::string err;
    // BringToFront 从根按窗口名找（支持在当前路径下找子元素）
    IUIAutomationElement* el = NULL;
    std::string tryPath = path == "~" ? "~/" + name : path + "/" + name;
    el = (IUIAutomationElement*)EgResolvePathUtf8(tryPath, err);
    if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    if (!el) { out = err; return false; }
    HWND h = ElemHwnd(el);
    if (h) {
        ForceForeground(h, el);
        out = "window brought to front";
    }
    else {
        // 无 hwnd：尝试 SetFocus
        IUIAutomationLegacyIAccessiblePattern* lia = NULL;
        HRESULT hr = el->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_IUIAutomationLegacyIAccessiblePattern, (void**)&lia);
        if (hr == S_OK && lia) { lia->DoDefaultAction(); lia->Release(); out = "focused via legacy accessible"; }
        else out = "element has no native window handle";
    }
    el->Release();
    return true;
}

// ---------------- 点击 ----------------
// 无光标点击（消息方式）
static bool MsgClick(HWND h, POINT screenPt, bool rightBtn) {
    POINT pt = screenPt;
    ScreenToClient(h, &pt);
    LPARAM lp = MAKELPARAM(pt.x, pt.y);
    if (rightBtn) {
        PostMessage(h, WM_RBUTTONDOWN, MK_RBUTTON, lp);
        Sleep(40);
        PostMessage(h, WM_RBUTTONUP, 0, lp);
        PostMessage(h, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(screenPt.x, screenPt.y));
    }
    else {
        PostMessage(h, WM_MOUSEMOVE, 0, lp);
        PostMessage(h, WM_LBUTTONDOWN, MK_LBUTTON, lp);
        Sleep(40);
        PostMessage(h, WM_LBUTTONUP, 0, lp);
    }
    return true;
}

// 中心点
static bool ElemCenter(IUIAutomationElement* el, POINT& pt) {
    EgRect r = ElemRect(el);
    if (r.right <= r.left || r.bottom <= r.top) return false;
    pt.x = (r.left + r.right) / 2;
    pt.y = (r.top + r.bottom) / 2;
    return true;
}
static bool UiPatternClick(IUIAutomationElement* el, std::string& out) {
    IUnknown* unk = NULL;
    // 1) Invoke（默认）
    if (SUCCEEDED(el->GetCurrentPattern(UIA_InvokePatternId, &unk)) && unk) {
        IUIAutomationInvokePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationInvokePattern, (void**)&p); unk->Release();
        if (p) { HRESULT hr = p->Invoke(); p->Release(); out = "InvokePattern"; return SUCCEEDED(hr); }
    }
    // 2) Toggle
    if (SUCCEEDED(el->GetCurrentPattern(UIA_TogglePatternId, &unk)) && unk) {
        IUIAutomationTogglePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationTogglePattern, (void**)&p); unk->Release();
        if (p) { HRESULT hr = p->Toggle(); p->Release(); out = "TogglePattern"; return SUCCEEDED(hr); }
    }
    // 3) SelectionItem
    if (SUCCEEDED(el->GetCurrentPattern(UIA_SelectionItemPatternId, &unk)) && unk) {
        IUIAutomationSelectionItemPattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationSelectionItemPattern, (void**)&p); unk->Release();
        if (p) { HRESULT hr = p->Select(); p->Release(); out = "SelectionItemPattern"; return SUCCEEDED(hr); }
    }
    // 4) ExpandCollapse
    if (SUCCEEDED(el->GetCurrentPattern(UIA_ExpandCollapsePatternId, &unk)) && unk) {
        IUIAutomationExpandCollapsePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationExpandCollapsePattern, (void**)&p); unk->Release();
        if (p) { HRESULT hr = p->Expand(); p->Release(); out = "ExpandCollapsePattern"; return SUCCEEDED(hr); }
    }
    // 5) LegacyIAccessible DoDefaultAction
    if (SUCCEEDED(el->GetCurrentPattern(UIA_LegacyIAccessiblePatternId, &unk)) && unk) {
        IUIAutomationLegacyIAccessiblePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationLegacyIAccessiblePattern, (void**)&p); unk->Release();
        if (p) { HRESULT hr = p->DoDefaultAction(); p->Release(); out = "LegacyIAccessible.DoDefaultAction"; return SUCCEEDED(hr); }
    }
    return false;
}

bool EgCmdClick(const std::string& path, const std::string& name, const std::string& btn, bool mouse, std::string& out) {
    std::string err;
    IUIAutomationElement* el = NULL;
    if (name.empty()) {
        el = (IUIAutomationElement*)EgResolvePathUtf8(path, err); // 点击当前上下文本身
    }
    else {
        std::string sub = (path == "~") ? "~/" + name : path + "/" + name;
        el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
        if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    }
    if (!el) { out = err; return false; }
    bool rightBtn = _stricmp(btn.c_str(), "right") == 0;
    bool ok = false;
    // 装饰光标：无 mouse 前缀的点击都展示（元素中心 + 名称）
    POINT center;
    bool haveCenter = ElemCenter(el, center);
    std::wstring dispName = ElemDisplayName(el);
    if (!rightBtn && !mouse) {
        ok = UiPatternClick(el, out);
        if (ok) {
            out = "clicked via " + out + " (no cursor)";
            if (haveCenter) OverlayNotifyClick(center.x, center.y, dispName.c_str());
            el->Release(); return true;
        }
    }
    if (!haveCenter) { el->Release(); out = "element has empty bounding rect"; return false; }
    if (mouse) {
        MouseSmoothMoveTo(center.x, center.y, 500);
        MouseClick(rightBtn);
        out = rightBtn ? "real-cursor right click done" : "real-cursor left click done";
        ok = true;
    }
    else {
        HWND h = ElemHwnd(el);
        if (!h) h = WindowFromPoint(center);
        HWND hRoot = h ? GetAncestor(h, GA_ROOT) : NULL;
        // 现代框架（Chromium/Electron/UWP/WinUI）忽略 WM_LBUTTONDOWN 消息点击；
        // 检测到时前台化 + 真实坐标点击（UIA rect 总可用，pattern 缺失的唯一出路）
        bool modern = false;
        if (hRoot) {
            wchar_t cls[96]{};
            GetClassNameW(hRoot, cls, 96);
            modern = wcsstr(cls, L"Chrome_WidgetWin") != NULL
                  || wcsstr(cls, L"CoreWindow") != NULL
                  || wcsstr(cls, L"ApplicationFrameWindow") != NULL
                  || wcsstr(cls, L"DesktopChildSiteBridge") != NULL;
        }
        if (modern && hRoot) {
            ForceForeground(hRoot, el);
            Sleep(120);
            MouseSmoothMoveTo(center.x, center.y, 300);
            MouseClick(rightBtn);
            out = rightBtn ? "right click via coordinate (modern window, foreground)"
                           : "click via coordinate (modern window, no invoke pattern)";
            ok = true;
        }
        else if (h) { MsgClick(h, center, rightBtn); out = rightBtn ? "right click via message (no cursor)" : "click via message (no cursor)"; ok = true; }
        else { out = "no hwnd for message click"; }
        if (ok) OverlayNotifyClick(center.x, center.y, dispName.c_str());
    }
    el->Release();
    return ok;
}

// ---------------- 拖拽 ----------------
static bool MsgDrag(HWND h, POINT from, POINT to) {
    POINT a = from, b = to;
    ScreenToClient(h, &a); ScreenToClient(h, &b);
    PostMessage(h, WM_MOUSEMOVE, 0, MAKELPARAM(a.x, a.y));
    PostMessage(h, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(a.x, a.y));
    const int steps = 24;
    for (int i = 1; i <= steps; i++) {
        double t = (double)i / steps;
        double e = t * t * (3 - 2 * t);
        int x = a.x + (int)((b.x - a.x) * e);
        int y = a.y + (int)((b.y - a.y) * e);
        PostMessage(h, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y));
        Sleep(16);
    }
    PostMessage(h, WM_LBUTTONUP, 0, MAKELPARAM(b.x, b.y));
    return true;
}

bool EgCmdDrag(const std::string& path, const std::string& name, long tx, long ty, bool mouse, std::string& out) {
    std::string err;
    std::string sub = (path == "~") ? "~/" + name : path + "/" + name;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
    if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    if (!el) { out = err; return false; }
    POINT from;
    if (!ElemCenter(el, from)) { el->Release(); out = "element has empty bounding rect"; return false; }
    // 拖动窗口元素时从标题栏开始（顶部中央），否则中心拖动只是选中内容
    CONTROLTYPEID ct = 0; el->get_CurrentControlType(&ct);
    if (ct == UIA_WindowControlTypeId) {
        EgRect wr = ElemRect(el);
        from.x = (wr.left + wr.right) / 2;
        from.y = wr.top + 15;
    }
    POINT to = { tx, ty };
    bool ok = false;
    if (mouse) {
        MouseSmoothMoveTo(from.x, from.y, 500);
        MouseButtonDown();
        MouseSmoothMoveTo(to.x, to.y, 500);
        MouseButtonUp();
        out = "real-cursor drag done";
        ok = true;
    }
    else {
        HWND h = ElemHwnd(el);
        if (!h) h = WindowFromPoint(from);
        if (h) { MsgDrag(h, from, to); out = "drag via message (no cursor)"; ok = true; }
        else out = "no hwnd for message drag; use 'mouse drag' instead";
        if (ok) OverlayNotifyDrag(from.x, from.y, to.x, to.y, ElemDisplayName(el).c_str());
    }
    el->Release();
    return ok;
}

bool EgCmdDragAt(long x1, long y1, long x2, long y2, std::string& out) {
    POINT from = { x1, y1 };
    POINT to = { x2, y2 };
    // 标题栏拖动分支：SendInput 真实拖拽对 HTCAPTION 窗口在无前台授权时常无效
    // （按下即触发 SC_MOVE 系统模态循环），改为直接 SetWindowPos 移动窗口
    HWND hPt = WindowFromPoint(from);
    HWND hRoot = hPt ? GetAncestor(hPt, GA_ROOT) : NULL;
    if (hRoot && IsWindow(hRoot)) {
        LRESULT ht = SendMessage(hRoot, WM_NCHITTEST, 0, MAKELPARAM(from.x, from.y));
        if (ht == HTCAPTION) {
            RECT rc{};
            if (GetWindowRect(hRoot, &rc)) {
                OverlayNotifyDrag(from.x, from.y, to.x, to.y, L"Window drag");
                int dx = to.x - from.x, dy = to.y - from.y;
                SetWindowPos(hRoot, NULL, rc.left + dx, rc.top + dy, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                char buf[160];
                snprintf(buf, sizeof buf, "window moved via caption: (%ld,%ld) -> (%ld,%ld) [offset %+d,%+d]",
                         x1, y1, x2, y2, dx, dy);
                out = buf;
                return true;
            }
        }
    }
    // 常规真实光标拖拽路径（文件拖拽、滑块等）
    MouseSmoothMoveTo(from.x, from.y, 400);
    MouseButtonDown();
    MouseSmoothMoveTo(to.x, to.y, 500);
    MouseButtonUp();
    OverlayNotifyDrag(from.x, from.y, to.x, to.y, L"Coordinate drag");
    char buf[128];
    snprintf(buf, sizeof buf, "dragat done (%ld,%ld) -> (%ld,%ld)", x1, y1, x2, y2);
    out = buf;
    return true;
}

// ---------------- 文本 ----------------
static std::wstring GetElementText(IUIAutomationElement* el) {
    IUnknown* unk = NULL;
    if (SUCCEEDED(el->GetCurrentPattern(UIA_ValuePatternId, &unk)) && unk) {
        IUIAutomationValuePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationValuePattern, (void**)&p); unk->Release();
        if (p) { BSTR v = NULL; if (SUCCEEDED(p->get_CurrentValue(&v)) && v) { std::wstring s(v); SysFreeString(v); p->Release(); return s; } p->Release(); }
    }
    BSTR n = NULL;
    if (SUCCEEDED(el->get_CurrentName(&n)) && n && *n) { std::wstring s(n); SysFreeString(n); return s; }
    if (n) SysFreeString(n);
    if (SUCCEEDED(el->GetCurrentPattern(UIA_LegacyIAccessiblePatternId, &unk)) && unk) {
        IUIAutomationLegacyIAccessiblePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationLegacyIAccessiblePattern, (void**)&p); unk->Release();
        if (p) { BSTR v = NULL; if (SUCCEEDED(p->get_CurrentValue(&v)) && v) { std::wstring s(v); SysFreeString(v); p->Release(); return s; } p->Release(); }
    }
    return L"";
}

bool EgCmdGetText(const std::string& path, const std::string& name, long pa, long pb, std::string& out) {
    std::string err;
    IUIAutomationElement* el = NULL;
    if (name.empty()) el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    else {
        std::string sub = (path == "~") ? "~/" + name : path + "/" + name;
        el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
        if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    }
    if (!el) { out = err; return false; }
    std::wstring text = GetElementText(el);
    el->Release();
    if (text.empty()) { out = "(no text)"; return false; }
    if (pa < 0) pa = 0;
    if (pb > 100) pb = 100;
    if (pb < pa) pb = pa;
    size_t n = text.size();
    size_t s = (size_t)((double)n * pa / 100.0);
    size_t e = (size_t)((double)n * pb / 100.0);
    if (s > n) s = n;
    if (e > n) e = n;
    out = EgWideToUtf8(text.substr(s, e - s).c_str(), (int)(e - s));
    return true;
}

// ---------------- 图像 ----------------
static IUIAutomationElementArray* FindImages(IUIAutomationElement* el) {
    IUIAutomationCondition* cond = NULL;
    VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = UIA_ImageControlTypeId;
    if (FAILED(g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) || !cond) return NULL;
    IUIAutomationElementArray* arr = NULL;
    el->FindAll(TreeScope_Descendants, cond, &arr);
    cond->Release();
    return arr;
}

bool EgCmdImages(const std::string& path, std::string& out) {
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    if (!el) { out = err; return false; }
    IUIAutomationElementArray* arr = FindImages(el);
    el->Release();
    if (!arr) { out = "(no images found)"; return true; }
    int cnt = 0; arr->get_Length(&cnt);
    out.clear();
    char line[600];
    snprintf(line, sizeof line, "images: %d\r\n", cnt);
    out += line;
    for (int i = 0; i < cnt; i++) {
        IUIAutomationElement* img = NULL;
        if (SUCCEEDED(arr->GetElement(i, &img)) && img) {
            wchar_t wline[600];
            EgRect r = ElemRect(img);
            std::wstring name = ElemDisplayName(img);
            if (name.empty()) name = L"(no name)";
            _snwprintf(wline, 599, L"[%d] %s | (%ld,%ld)-(%ld,%ld)\r\n", i, name.c_str(), r.left, r.top, r.right, r.bottom);
            out += EgWideToUtf8(wline);
            img->Release();
        }
    }
    arr->Release();
    return true;
}

bool EgCmdSnap(const std::string& path, const std::string& name, std::string& out) {
    std::string err;
    IUIAutomationElement* el = NULL;
    if (name.empty()) {
        el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    }
    else {
        std::string sub = (path == "~") ? "~/" + name : path + "/" + name;
        el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
        if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    }
    if (!el) { out = err; return false; }
    // 目标：指定窗口名 → 该窗口；未指定 → 当前上下文向上找最近窗口
    IUIAutomationElement* target = name.empty() ? FindWindowAncestor(el) : el;
    if (!target) target = el;
    EgRect r = ElemRect(target);
    HWND th = ElemHwnd(target);
    if (target != el) target->Release();
    el->Release();
    if (r.right <= r.left || r.bottom <= r.top) { out = "target has empty rect"; return false; }
    std::wstring file;
    if (!CaptureRectToPng(r, th, file)) { out = "capture failed"; return false; }
    out = EgWideToUtf8(file.c_str());
    return true;
}

// ---------------- 键盘输入 (send) ----------------
// 修饰键按下/抬起
static void SendVk(DWORD vk, bool up) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = (WORD)vk;
    // 必须携带扫描码：Chromium/DevTools 前端按扫描码处理键盘事件，
    // wScan=0 的纯 VK 注入会被 DevTools（如控制台提示符）忽略
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(in));
}
static void SendUnicodeChar(wchar_t c) {
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wScan = (WORD)c;
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wScan = (WORD)c;
    in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT) * 2);
}
static void SendVkTap(DWORD vk) {
    SendVk(vk, false);
    SendVk(vk, true);
}
// 键名 → VK 码（tap 类），返回 false 表示未识别
static bool NamedKeyVk(const std::wstring& k, DWORD& vk) {
    // 单字母/数字直发 VK（绕过 IME，用于应用快捷键如 Stellarium 的 [a]/[c]/[v]）
    if (k.size() == 1) {
        wchar_t c = towlower(k[0]);
        if (c >= L'a' && c <= L'z') { vk = 0x41 + (c - L'a'); return true; }
        if (c >= L'0' && c <= L'9') { vk = 0x30 + (c - L'0'); return true; }
    }
    struct { const wchar_t* n; DWORD v; } map[] = {
        { L"enter", VK_RETURN }, { L"tab", VK_TAB }, { L"esc", VK_ESCAPE },
        { L"up", VK_UP }, { L"down", VK_DOWN }, { L"left", VK_LEFT }, { L"right", VK_RIGHT },
        { L"del", VK_DELETE }, { L"delete", VK_DELETE }, { L"bs", VK_BACK }, { L"backspace", VK_BACK },
        { L"space", VK_SPACE }, { L"home", VK_HOME }, { L"end", VK_END },
        { L"pgup", VK_PRIOR }, { L"pgdn", VK_NEXT }, { L"ins", VK_INSERT },
        { L"f1", VK_F1 }, { L"f2", VK_F2 }, { L"f3", VK_F3 }, { L"f4", VK_F4 },
        { L"f5", VK_F5 }, { L"f6", VK_F6 }, { L"f7", VK_F7 }, { L"f8", VK_F8 },
        { L"f9", VK_F9 }, { L"f10", VK_F10 }, { L"f11", VK_F11 }, { L"f12", VK_F12 },
    };
    for (auto& e : map) if (_wcsicmp(k.c_str(), e.n) == 0) { vk = e.v; return true; }
    return false;
}
// 修饰键 → VK，返回 false 表示非修饰键
static bool ModifierVk(const std::wstring& k, DWORD& vk) {
    if (_wcsicmp(k.c_str(), L"ctrl") == 0 || _wcsicmp(k.c_str(), L"control") == 0) { vk = VK_CONTROL; return true; }
    if (_wcsicmp(k.c_str(), L"alt") == 0)    { vk = VK_MENU;  return true; }
    if (_wcsicmp(k.c_str(), L"win") == 0)    { vk = VK_LWIN;  return true; }
    if (_wcsicmp(k.c_str(), L"shift") == 0)  { vk = VK_SHIFT; return true; }
    return false;
}
// 发送一段文本（解析 [键] / \n / \t / 修饰键保持）
// 修饰键跨段保持：下一个普通键输入（tap/字符）完成后自动释放全部保持的修饰键
static void SendTextSegment(const std::wstring& text, std::vector<DWORD>& held) {
    auto flushHeld = [&held]() {
        for (size_t j = held.size(); j > 0; j--) SendVk(held[j - 1], true);
        held.clear();
    };
    for (size_t i = 0; i < text.size(); i++) {
        wchar_t c = text[i];
        if (c == L'[') {
            size_t close = text.find(L']', i + 1);
            if (close != std::wstring::npos) {
                std::wstring name = text.substr(i + 1, close - i - 1);
                DWORD vk;
                if (ModifierVk(name, vk)) {
                    SendVk(vk, false);
                    bool dup = false; for (DWORD h : held) if (h == vk) dup = true;
                    if (!dup) held.push_back(vk);
                    i = close;
                    continue;
                }
                if (NamedKeyVk(name, vk)) { SendVkTap(vk); flushHeld(); i = close; continue; }
                // 未识别的 [xxx]：按原样逐字符发送
            }
        }
        if (c == L'\\' && i + 1 < text.size()) {
            wchar_t n = text[i + 1];
            if (n == L'n' || n == L'N') { SendVkTap(VK_RETURN); flushHeld(); i++; continue; }
            if (n == L't' || n == L'T') { SendVkTap(VK_TAB); flushHeld(); i++; continue; }
            if (n == L'\\') { SendUnicodeChar(L'\\'); flushHeld(); i++; continue; }
        }
        // 修饰键按住时字母/数字改用 VK 事件（UNICODE 输入不携带 Ctrl/Alt 状态，快捷键会失效）
        // 空格同理走 VK_SPACE 且不释放修饰键（"[Ctrl] a" 这类带空格的组合键写法）
        if (!held.empty()) {
            if (c == L' ') { SendVkTap(VK_SPACE); continue; }
            if (c >= L'a' && c <= L'z') { SendVkTap(0x41 + (c - L'a')); flushHeld(); continue; }
            if (c >= L'A' && c <= L'Z') { SendVkTap(0x41 + (c - L'A')); flushHeld(); continue; }
            if (c >= L'0' && c <= L'9') { SendVkTap(0x30 + (c - L'0')); flushHeld(); continue; }
            // 常用符号 → OEM VK（Ctrl+` 等 DevTools 快捷键需要）
            static const std::wstring syms = L"`~-=[]\\;',./";
            static const DWORD symvk[] = { VK_OEM_3, VK_OEM_3, VK_OEM_MINUS, VK_OEM_PLUS, VK_OEM_4, VK_OEM_6,
                                           VK_OEM_5, VK_OEM_1, VK_OEM_7, VK_OEM_COMMA, VK_OEM_PERIOD, VK_OEM_2 };
            size_t si = syms.find(c);
            if (si != std::wstring::npos) { SendVkTap(symvk[si]); flushHeld(); continue; }
        }
        // QQNT/Chromium 会丢弃 KEYEVENTF_UNICODE 注入（实测 SendKeys 的 VK+扫描码可达而
        // UNICODE 事件被忽略）：可映射字符一律优先走 VK+扫描码路径，无法映射再退回 UNICODE
        {
            SHORT vs = VkKeyScanW(c);
            if (vs != -1) {
                BYTE fl = (BYTE)((vs >> 8) & 0xFF);
                DWORD vk = (DWORD)(vs & 0xFF);
                // 需要 Ctrl/Alt 参与的字符不强制走 VK（会污染修饰键状态），退回 UNICODE
                if (!(fl & (2 | 4))) {
                    bool sh = (fl & 1) != 0;
                    if (sh) SendVk(VK_SHIFT, false);
                    SendVkTap(vk);
                    if (sh) SendVk(VK_SHIFT, true);
                    flushHeld();
                    continue;
                }
            }
        }
        SendUnicodeChar(c);
        flushHeld();
    }
}
// 热键授权法：注册私有热键 → SendInput 按下 → 引擎线程成为"最后输入"持有者 → 获得抢前台权利
static bool HotKeyForeground(HWND h) {
    const int id = 0x45471;
    if (!RegisterHotKey(NULL, id, MOD_ALT | MOD_NOREPEAT, VK_F13)) return false;
    INPUT in[4]{};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_MENU;                    // ALT down
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = VK_F13;                     // F13 down
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = VK_F13; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD; in[3].ki.wVk = VK_MENU; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
    bool granted = false;
    MSG msg;
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < 600) {
        if (PeekMessageW(&msg, NULL, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) { granted = true; break; }
        Sleep(10);
    }
    UnregisterHotKey(NULL, id);
    if (!granted) return false;
    SetForegroundWindow(h);
    return GetForegroundWindow() == h;
}

// 强制将窗口带到前台（多级策略），send/click 键盘输入依赖焦点正确
static void ForceForeground(HWND h, IUIAutomationElement* el) {
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    if (GetForegroundWindow() == h) return;
    // 方法0a：热键授权法（最可靠）
    if (HotKeyForeground(h)) return;
    // 方法0b：UIA SetFocus（特权激活，可激活任意元素）
    if (el) {
        el->SetFocus();
        if (GetForegroundWindow() == h) return;
    }
    // 方法1：ALT 键技巧
    keybd_event(VK_MENU, 0, 0, 0);
    BOOL ok = SetForegroundWindow(h);
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    // 方法2：AttachThreadInput
    if (!ok || GetForegroundWindow() != h) {
        DWORD fgTid = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
        DWORD myTid = GetCurrentThreadId();
        BOOL att = AttachThreadInput(myTid, fgTid, TRUE);
        SetForegroundWindow(h);
        if (att) AttachThreadInput(myTid, fgTid, FALSE);
    }
    // 方法3：TOPMOST 技巧（置顶抢焦点后取消置顶）
    if (GetForegroundWindow() != h) {
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(h);
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    // 方法4：SwitchToThisWindow
    if (GetForegroundWindow() != h) {
        typedef void (WINAPI *STWFn)(HWND, BOOL);
        STWFn stw = (STWFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SwitchToThisWindow");
        if (stw) stw(h, TRUE);
    }
    // 方法5：最小化抢占前台的窗口后重试（应对全屏应用循环抢焦点）
    if (GetForegroundWindow() != h) {
        HWND fg = GetForegroundWindow();
        if (fg && fg != h) ShowWindow(fg, SW_MINIMIZE);
        SetForegroundWindow(h);
    }
    BringWindowToTop(h);
    Sleep(100);
}

// 消息式键盘兜底（不依赖前台焦点）
static void MsgKeyTap(HWND h, DWORD vk) {
    PostMessage(h, WM_KEYDOWN, vk, 0);
    PostMessage(h, WM_KEYUP, vk, 0);
}
static void MsgChar(HWND h, wchar_t c) {
    if (c == L'\r') { MsgKeyTap(h, VK_RETURN); Sleep(2); return; }
    PostMessage(h, WM_CHAR, (WPARAM)c, 0);
    // 高频连发 PostMessage 会丢字（Chromium 消息队列竞争），字符间加微间隔
    Sleep(2);
}
static void MsgTextSegment(HWND h, const std::wstring& text, std::vector<DWORD>& held) {
    auto flushHeld = [&held, h]() {
        for (size_t j = held.size(); j > 0; j--) PostMessage(h, WM_KEYUP, held[j - 1], 0);
        held.clear();
    };
    for (size_t i = 0; i < text.size(); i++) {
        wchar_t c = text[i];
        if (c == L'[') {
            size_t close = text.find(L']', i + 1);
            if (close != std::wstring::npos) {
                std::wstring name = text.substr(i + 1, close - i - 1);
                DWORD vk;
                if (ModifierVk(name, vk)) {
                    PostMessage(h, WM_KEYDOWN, vk, 0);
                    bool dup = false; for (DWORD x : held) if (x == vk) dup = true;
                    if (!dup) held.push_back(vk);
                    i = close;
                    continue;
                }
                if (NamedKeyVk(name, vk)) { MsgKeyTap(h, vk); flushHeld(); i = close; continue; }
            }
        }
        if (c == L'\\' && i + 1 < text.size()) {
            wchar_t n = text[i + 1];
            if (n == L'n' || n == L'N') { MsgKeyTap(h, VK_RETURN); flushHeld(); i++; continue; }
            if (n == L't' || n == L'T') { MsgKeyTap(h, VK_TAB); flushHeld(); i++; continue; }
            if (n == L'\\') { MsgChar(h, L'\\'); flushHeld(); i++; continue; }
        }
        MsgChar(h, c);
        flushHeld();
    }
}

bool EgCmdSend(const std::string& path, const std::string& seq, std::string& out) {
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    if (!el) { out = err; return false; }
    IUIAutomationElement* win = FindWindowAncestor(el);
    if (!win) win = el;
    HWND h = ElemHwnd(win);
    // 拉前台（会话激活窗口不随真人切窗改变，每次 send 都确保焦点归位）
    // 路径为 ~（无目标窗口）时强制 SendInput 直发当前前台（开始菜单/搜索框场景）
    bool noTarget = (path == "~");
    bool focused = false;
    if (h && !noTarget) {
        ForceForeground(h, win);
        focused = (GetForegroundWindow() == h);
    }
    else {
        focused = true; // 键盘直发当前前台
    }
    if (win != el) win->Release();
    el->Release();

    // 解析序列：\x01T<text> \x01W<seconds>
    // 前台确认 → SendInput 真实键盘；未确认 → WM_CHAR/WM_KEYDOWN 消息式兜底（直达焦点子窗口）
    std::vector<DWORD> held;
    int segments = 0;
    size_t i = 0;
    HWND msgTarget = h;
    if (!focused) {
        GUITHREADINFO gti{ sizeof(gti) };
        if (GetGUIThreadInfo(GetWindowThreadProcessId(h, NULL), &gti) && gti.hwndFocus)
            msgTarget = gti.hwndFocus;
    }
    while (i < seq.size()) {
        if (seq[i] != '\x01') { i++; continue; }
        char type = (i + 1 < seq.size()) ? seq[i + 1] : 0;
        size_t end = seq.find('\x01', i + 2);
        if (end == std::string::npos) end = seq.size();
        std::string body = seq.substr(i + 2, end - i - 2);
        if (type == 'T') {
            std::wstring text = EgUtf8ToWide(body);
            if (focused) SendTextSegment(text, held);
            else MsgTextSegment(msgTarget, text, held);
            segments++;
        }
        else if (type == 'W') {
            double sec = atof(body.c_str());
            if (sec > 0) Sleep((DWORD)(sec * 1000));
        }
        i = end;
    }
    for (size_t j = held.size(); j > 0; j--) {
        if (focused) SendVk(held[j - 1], true);
        else PostMessage(msgTarget, WM_KEYUP, held[j - 1], 0);
    }
    char buf[160];
    snprintf(buf, sizeof buf, "send done (%d segments)%s", segments,
             focused ? "" : " [message-mode: focus not confirmed]");
    out = buf;
    return true;
}

// sendpost：PostMessage 直投 WM_CHAR/WM_KEYDOWN 到键盘焦点 HWND。
// 用途：SYSTEM 会话 SendInput 注入的字符键被 Chromium WebContents（DevTools 提示符、
// 网页编辑器如 MathQuill）的 TSF 管道忽略，消息式投递可绕过。不支持真实修饰键组合。
bool EgCmdSendPost(const std::string& path, const std::string& seq, std::string& out) {
    HWND h = NULL;
    if (path == "~" || path.empty()) {
        GUITHREADINFO gti{ sizeof(gti) };
        if (GetGUIThreadInfo(0, &gti) && gti.hwndFocus) h = gti.hwndFocus;
        if (!h) h = GetForegroundWindow();
    }
    else {
        std::string err;
        IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
        if (!el) { out = err; return false; }
        IUIAutomationElement* win = FindWindowAncestor(el);
        if (!win) win = el;
        h = ElemHwnd(win);
        if (win != el) win->Release();
        el->Release();
        if (h) {
            GUITHREADINFO gti{ sizeof(gti) };
            if (GetGUIThreadInfo(GetWindowThreadProcessId(h, NULL), &gti) && gti.hwndFocus)
                h = gti.hwndFocus; // 元素命中窗口时仍优先焦点子窗口
        }
    }
    if (!h) { out = "sendpost: no target hwnd"; return false; }
    std::vector<DWORD> held;
    int segments = 0;
    size_t i = 0;
    while (i < seq.size()) {
        if (seq[i] != '\x01') { i++; continue; }
        char type = (i + 1 < seq.size()) ? seq[i + 1] : 0;
        size_t end = seq.find('\x01', i + 2);
        if (end == std::string::npos) end = seq.size();
        std::string body = seq.substr(i + 2, end - i - 2);
        if (type == 'T') {
            MsgTextSegment(h, EgUtf8ToWide(body), held);
            segments++;
        }
        else if (type == 'W') {
            double sec = atof(body.c_str());
            if (sec > 0) Sleep((DWORD)(sec * 1000));
        }
        i = end;
    }
    char buf[96];
    snprintf(buf, sizeof buf, "sendpost done (%d segments)", segments);
    out = buf;
    return true;
}

// click at (x,y)：物理点击指定坐标（强制焦点到该窗口，用于 modal 对话框等 UIA 盲区）
bool EgCmdClickAt(long x, long y, const std::string& btn, std::string& out) {
    MouseSmoothMoveTo((int)x, (int)y, 400);
    MouseClick(btn == "right");
    char buf[96];
    snprintf(buf, sizeof buf, "%s clicked at (%ld,%ld) with real cursor", btn == "right" ? "right" : "left", x, y);
    out = buf;
    OverlayNotifyClick(x, y, L"Coordinate click");
    return true;
}

bool EgCmdMouseMove(long x, long y, std::string& out) {
    MouseSmoothMoveTo((int)x, (int)y, 400); // 平滑悬停，不点击（供滚轮悬停、焦点探测用）
    char buf[64];
    snprintf(buf, sizeof buf, "cursor hovering at (%ld,%ld)", x, y);
    out = buf;
    return true;
}

// ---------------- tree：全树缩进输出 ----------------
static void TreeRec(IUIAutomationElement* el, int depth, int maxDepth,
                    int& count, int maxCount, std::wstring& out) {
    if (depth > maxDepth || count >= maxCount) return;
    IUIAutomationElement* child = NULL;
    if (FAILED(g_walker->GetFirstChildElement(el, &child)) || !child) return;
    while (child && count < maxCount) {
        if (IsControlElem(child)) {
            count++;
            std::wstring tn = ElemTypeName(child);
            BSTR bn = NULL;
            child->get_CurrentName(&bn);
            RECT r{};
            child->get_CurrentBoundingRectangle(&r);
            wchar_t line[600];
            _snwprintf(line, 599, L"%*s[%d] %s | %s | (%ld,%ld)-(%ld,%ld)\n",
                       depth * 2, L"", depth, tn.c_str(),
                       (bn && *bn) ? bn : L"",
                       r.left, r.top, r.right, r.bottom);
            out += line;
            if (bn) SysFreeString(bn);
            TreeRec(child, depth + 1, maxDepth, count, maxCount, out);
        }
        IUIAutomationElement* next = NULL;
        if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
        child->Release();
        child = next;
    }
    if (child) child->Release();
}

// --json 版递归（嵌套对象）
static void JsonTreeRec(IUIAutomationElement* el, int depth, int maxDepth,
                        int& count, int maxCount, std::string& out) {
    if (depth > maxDepth || count >= maxCount) return;
    IUIAutomationElement* child = NULL;
    if (FAILED(g_walker->GetFirstChildElement(el, &child)) || !child) return;
    bool first = true;
    bool opened = false;
    while (child && count < maxCount) {
        if (IsControlElem(child)) {
            if (!opened) { out += ",\"children\":["; opened = true; }
            count++;
            if (!first) out += ",";
            first = false;
            std::wstring name = ElemDisplayName(child);
            if (name.empty()) name = L"(no name)";
            RECT r{};
            child->get_CurrentBoundingRectangle(&r);
            char buf[160];
            out += "{\"name\":\"" + JsonStr(name) + "\",\"type\":\"" + JsonStr(ElemTypeName(child)) + "\",\"rect\":[";
            snprintf(buf, sizeof buf, "%ld,%ld,%ld,%ld]", r.left, r.top, r.right, r.bottom);
            out += buf;
            JsonTreeRec(child, depth + 1, maxDepth, count, maxCount, out);
            out += "}";
        }
        IUIAutomationElement* next = NULL;
        if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
        child->Release();
        child = next;
    }
    if (child) child->Release();
    if (opened) out += "]";
}

bool EgCmdTree(const std::string& path, const std::string& name, bool json, std::string& out) {
    std::string err;
    std::string p = path;
    if (!name.empty()) {
        if (name[0] == '~') p = name;
        else if (p == "~" || p.empty()) p = "~/" + name;
        else p += "/" + name;
    } // tree "窗口名" 单命令直达
    // 桌面根拒绝 tree：会深搜 UIA 桌面子树，假死 provider 单次调用阻塞 60s；
    // 先 activate 窗口或用 list windows
    if (p.empty() || p == "~" || p == "~/") {
        out = "tree on desktop root is not supported; use 'list windows' or activate a window first";
        return false;
    }
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(p, err);
    if (!el) { out = err; return false; }
    if (json) {
        std::wstring wname = ElemDisplayName(el);
        if (wname.empty()) wname = L"(no name)";
        RECT r{};
        el->get_CurrentBoundingRectangle(&r);
        char buf[192];
        snprintf(buf, sizeof buf, "{\"name\":\"%s\",\"type\":\"%s\",\"rect\":[%ld,%ld,%ld,%ld]",
                 JsonStr(wname).c_str(), JsonStr(ElemTypeName(el)).c_str(),
                 r.left, r.top, r.right, r.bottom);
        out = buf;
        int count = 0;
        JsonTreeRec(el, 0, 12, count, 600, out);
        out += "}";
        el->Release();
        return true;
    }
    std::wstring tree;
    int count = 0;
    TreeRec(el, 0, 12, count, 600, tree);
    el->Release();
    if (tree.empty()) { out = "(no elements)"; return true; }
    out = EgWideToUtf8(tree.c_str());
    return true;
}

// ---------------- waitfor：轮询等待窗口/元素出现 ----------------
// 按名找顶层窗口（Window/Pane，名字子串匹配，不检查空 rect 以兼容最小化窗口）
static IUIAutomationElement* FindTopWindowByName(const std::wstring& key) {
    // 先走 EnumWindows 防挂匹配（与 activate/list windows 同口径，不被挂起/提权窗口拖死）
    IUIAutomationElement* fast = FindTopWindowFast(key);
    if (fast) return fast;
    return FindTopWindowDeep(key); // 逐窗口兜底，不碰桌面根 UIA 子树（假死 provider 会阻塞 30-60s）
}

bool EgCmdWaitFor(const std::string& path, const std::string& name, long timeoutMs, std::string& out) {
    if (name.empty()) { out = "usage: waitfor \"name\" [seconds]"; return false; }
    if (timeoutMs <= 0) timeoutMs = 10000;
    std::wstring key = EgUtf8ToWide(name);
    DWORD start = GetTickCount();
    std::string err;
    while (GetTickCount() - start < (DWORD)timeoutMs) {
        // 1) 顶层窗口
        IUIAutomationElement* el = FindTopWindowByName(key);
        if (el) {
            EgRect r = ElemRect(el);
            std::wstring dn = ElemDisplayName(el);
            HWND h = ElemHwnd(el);
            char buf[800];
            snprintf(buf, sizeof buf, "[OK] window: %s | %s | (%ld,%ld)-(%ld,%ld)%s",
                     EgWideToUtf8(dn.c_str()).c_str(),
                     EgWideToUtf8(ElemTypeName(el).c_str()).c_str(),
                     r.left, r.top, r.right, r.bottom, h ? " | hwnd" : "");
            out = buf;
            el->Release();
            return true;
        }
        // 2) 当前路径下的子元素（仅当路径非根）
        if (path != "~" && !path.empty()) {
            el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
            if (el) {
                IUIAutomationElement* f = WalkChildrenFind(el, key);
                if (!f) f = DfsFind(el, key, 1500);
                el->Release();
                if (f) {
                    EgRect r = ElemRect(f);
                    char buf[800];
                    snprintf(buf, sizeof buf, "[OK] element: %s | (%ld,%ld)-(%ld,%ld)",
                             EgWideToUtf8(ElemDisplayName(f).c_str()).c_str(),
                             r.left, r.top, r.right, r.bottom);
                    out = buf;
                    f->Release();
                    return true;
                }
            }
        }
        Sleep(300);
    }
    char buf[160];
    snprintf(buf, sizeof buf, "[TIMEOUT] waitfor \"%s\": not found within %ld ms", name.c_str(), timeoutMs);
    out = buf;
    return false;
}

// ---------------- find：跨全部顶层窗口深搜元素 ----------------
static void NameTokens(const std::wstring& key, std::vector<std::wstring>& toks) {
    std::wstring cur;
    for (wchar_t c : key) {
        if (c == L' ') { if (!cur.empty()) { toks.push_back(cur); cur.clear(); } }
        else cur += c;
    }
    if (!cur.empty()) toks.push_back(cur);
}
// 多 token：全部 token 都必须是显示名的子串（不区分大小写）
static bool NameMatchAll(const std::wstring& displayName, const std::vector<std::wstring>& toks) {
    std::wstring dn = Lower(displayName);
    if (dn.empty()) return false;
    for (auto& t : toks) if (dn.find(Lower(t)) == std::wstring::npos) return false;
    return !toks.empty();
}
static void FindRec(IUIAutomationElement* el, const std::wstring& pathSoFar,
                    const std::vector<std::wstring>& toks,
                    int depth, int& hits, int& visited, DWORD deadline, std::string& out) {
    if (depth <= 0 || hits >= 30 || visited >= 8000 || GetTickCount() >= deadline) return;
    IUIAutomationCacheRequest* cache = FindCache();
    IUIAutomationElement* child = NULL;
    HRESULT hr = cache ? g_walker->GetFirstChildElementBuildCache(el, cache, &child)
                       : g_walker->GetFirstChildElement(el, &child);
    if (FAILED(hr) || !child) return;
    while (child && hits < 30 && visited < 8000 && GetTickCount() < deadline) {
        if (CachedIsControl(child)) {
            visited++;
            std::wstring dn = CachedDisplayName(child);
            if (dn.empty()) dn = L"(no name)";
            if (NameMatchAll(dn, toks)) {
                hits++;
                EgRect r = ElemRect(child);
                char buf[1200];
                snprintf(buf, sizeof buf, "%s | %s | (%ld,%ld)-(%ld,%ld)\r\n",
                         EgWideToUtf8((pathSoFar + L"/" + dn).c_str()).c_str(),
                         EgWideToUtf8(ElemTypeName(child).c_str()).c_str(),
                         r.left, r.top, r.right, r.bottom);
                out += buf;
            }
            FindRec(child, pathSoFar + L"/" + dn, toks, depth - 1, hits, visited, deadline, out);
        }
        IUIAutomationElement* next = NULL;
        HRESULT hrn = cache ? g_walker->GetNextSiblingElementBuildCache(child, cache, &next)
                            : g_walker->GetNextSiblingElement(child, &next);
        if (FAILED(hrn)) next = NULL;
        child->Release();
        child = next;
    }
    if (child) child->Release();
}

bool EgCmdFind(const std::string& name, std::string& out) {
    if (name.empty()) { out = "usage: find \"name\""; return false; }
    std::vector<std::wstring> toks;
    NameTokens(EgUtf8ToWide(name), toks);
    if (toks.empty()) { out = "usage: find \"name\""; return false; }
    out.clear();
    int hits = 0;
    int visited = 0;
    // 顶层窗口枚举：Win32 EnumWindows 为准（与 list windows/activate 同口径，
    // 不漏提权 owned dialog；UIA 桌面子树枚举会被挂起窗口拖死 ~30s）
    std::vector<HWND> wins;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (WindowListable(hwnd, nullptr, 0))
            ((std::vector<HWND>*)lp)->push_back(hwnd);
        return TRUE;
    }, (LPARAM)&wins);
    EgLog("find: begin \"%s\", %d top windows, total budget 8000 ms", name.c_str(), (int)wins.size());
    for (HWND w : wins) {
        wchar_t t[128] = L"";
        DWORD_PTR res = 0;
        SendMessageTimeoutW(w, WM_GETTEXT, 127, (LPARAM)t, SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &res);
        EgLog("find: top hwnd=%p title=%s", (void*)w, EgWideToUtf8(t).c_str());
    }
    // 双层预算：每扇顶层窗口最多 2s，全部窗口合计最多 8s，超时跳过返回已得结果
    DWORD start = GetTickCount();
    DWORD totalDeadline = start + 8000;
    for (HWND h : wins) {
        if (hits >= 30) break;
        DWORD now = GetTickCount();
        if (now >= totalDeadline) break;
        DWORD winDeadline = now + 2000;
        if (winDeadline > totalDeadline) winDeadline = totalDeadline;
        DWORD t0 = GetTickCount();
        IUIAutomationElement* el = NULL;
        if (!EgElementFromHandleTimed(h, 1000, &el)) continue;
        EgLog("find: hwnd=%p efh ok %lu ms", (void*)h, GetTickCount() - t0);
        std::wstring dn = ElemDisplayName(el);
        EgLog("find: hwnd=%p name=%s %lu ms", (void*)h,
              EgWideToUtf8(dn.c_str()).c_str(), GetTickCount() - t0);
        if (dn.empty()) dn = L"(no name)";
        if (NameMatchAll(dn, toks)) {
            hits++;
            EgRect r = ElemRect(el);
            char buf[800];
            snprintf(buf, sizeof buf, "%s | %s | (%ld,%ld)-(%ld,%ld)\r\n",
                     EgWideToUtf8(dn.c_str()).c_str(),
                     EgWideToUtf8(ElemTypeName(el).c_str()).c_str(),
                     r.left, r.top, r.right, r.bottom);
            out += buf;
        }
        FindRec(el, dn, toks, 6, hits, visited, winDeadline, out);
        EgLog("find: hwnd=%p walk done %lu ms visited=%d", (void*)h, GetTickCount() - t0, visited);
        el->Release();
    }
    if (!hits) { out = "no matches for: " + name; return false; }
    char buf[64];
    snprintf(buf, sizeof buf, "(%d matches)", hits);
    out += buf;
    return true;
}

// ---------------- 窗口管理：winmove / winresize / winmin / winrestore ----------------
static bool WinTargetFromName(const std::string& name, HWND& h, std::string& out) {
    IUIAutomationElement* el = FindTopWindowByName(EgUtf8ToWide(name));
    if (!el) { out = "window not found: " + name; return false; }
    h = ElemHwnd(el);
    el->Release();
    if (!h) { out = "element has no native window handle"; return false; }
    return true;
}

bool EgCmdWinMove(const std::string& name, long x, long y, std::string& out) {
    HWND h = NULL;
    if (!WinTargetFromName(name, h, out)) return false;
    if (IsIconic(h)) ShowWindow(h, SW_SHOWNOACTIVATE); // 最小化窗口先还原（无激活）
    if (!SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)) {
        out = "SetWindowPos failed"; return false;
    }
    char buf[128];
    snprintf(buf, sizeof buf, "window moved to (%ld,%ld)", x, y);
    out = buf;
    return true;
}

bool EgCmdWinResize(const std::string& name, long w, long h, std::string& out) {
    HWND hwnd = NULL;
    if (!WinTargetFromName(name, hwnd, out)) return false;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (w <= 0 || h <= 0) { out = "invalid size (must be > 0)"; return false; }
    if (!SetWindowPos(hwnd, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
        out = "SetWindowPos failed"; return false;
    }
    char buf[128];
    snprintf(buf, sizeof buf, "window resized to %ldx%ld", w, h);
    out = buf;
    return true;
}

bool EgCmdWinMin(const std::string& name, std::string& out) {
    HWND h = NULL;
    if (!WinTargetFromName(name, h, out)) return false;
    ShowWindow(h, SW_MINIMIZE);
    out = "window minimized";
    return true;
}

bool EgCmdWinRestore(const std::string& name, std::string& out) {
    HWND h = NULL;
    if (!WinTargetFromName(name, h, out)) return false;
    ShowWindow(h, SW_RESTORE);
    out = "window restored";
    return true;
}

// ---------------- scroll：滚轮 ----------------
// 无光标模式：WM_MOUSEWHEEL 消息直发元素窗口；mouse 模式：平滑移动真实光标到元素中心再 SendInput 滚轮
bool EgCmdScroll(const std::string& path, const std::string& name,
                 const std::string& dir, long count, bool mouse, std::string& out) {
    std::string err;
    if (count <= 0) count = 3;
    long delta = (_wcsicmp(EgUtf8ToWide(dir).c_str(), L"down") == 0) ? -1 : 1;
    delta *= 120 * count;

    // 无目标（path 为桌面根且未指定元素）：滚动当前前台窗口——真滚轮于光标当前位置，
    // 对 Chromium/传统窗口均有效（桌面根的 hwnd 是 ProgMan，发消息滚不了任何应用）
    if (path == "~" && name.empty()) {
        HWND hFg = GetForegroundWindow();
        if (!hFg) { out = "no foreground window to scroll"; return false; }
        POINT p{};
        GetCursorPos(&p);
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.mouseData = (DWORD)delta;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        SendInput(1, &in, sizeof(in));
        char buf2[160];
        snprintf(buf2, 160, "scrolled %s %ld (foreground wheel at %ld,%ld)",
                 dir.c_str(), count, p.x, p.y);
        out = buf2;
        return true;
    }

    std::string p = path;
    if (!name.empty()) {
        if (p == "~" || p.empty()) p = "~/" + name;
        else p += "/" + name;
    }
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(p, err);
    if (!el) { out = err; return false; }

    IUIAutomationElement* win = FindWindowAncestor(el);
    if (!win) win = el;
    HWND h = ElemHwnd(win);
    if (win != el) win->Release();

    POINT center{};
    bool haveCenter = ElemCenter(el, center);
    el->Release();

    // Chromium 忽略 PostMessage 的 WM_MOUSEWHEEL，检测到时自动升级为真滚轮
    bool chromium = false;
    if (h) {
        wchar_t cls[64]{};
        GetClassNameW(h, cls, 64);
        if (wcsstr(cls, L"Chrome_WidgetWin")) chromium = true;
        HWND hRoot = GetAncestor(h, GA_ROOT);
        if (hRoot && hRoot != h) {
            wchar_t cls2[64]{};
            GetClassNameW(hRoot, cls2, 64);
            if (wcsstr(cls2, L"Chrome_WidgetWin")) chromium = true;
        }
    }

    char buf[160];
    if ((mouse || chromium) && haveCenter) {
        MouseSmoothMoveTo(center.x, center.y, 300);
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.mouseData = (DWORD)delta;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        SendInput(1, &in, sizeof(in));
        snprintf(buf, 160, "scrolled %s %ld (real wheel at %ld,%ld%s)",
                 dir.c_str(), count, center.x, center.y, chromium ? ", chromium auto" : "");
    }
    else if (h) {
        // 无光标：WM_MOUSEWHEEL 消息（lParam 屏幕坐标）
        POINT pt = haveCenter ? center : POINT{ 0, 0 };
        PostMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, (short)delta),
                     MAKELPARAM(pt.x, pt.y));
        snprintf(buf, 160, "scrolled %s %ld (message mode, hwnd=%p)",
                 dir.c_str(), count, (void*)h);
    }
    else { out = "target has no hwnd"; return false; }
    out = buf;
    return true;
}

// ---------------- js：网页 JS 执行 ----------------
// 原理：Chromium 地址栏的 javascript: URL 经 UIA ValuePattern 直写时不触发粘贴剥离，
// Invoke 聚焦后 Enter 即在页面上下文执行。结果写入 document.title 从窗口标题回读。
// 代码经 base64+atob 内嵌，规避引号/特殊字符问题。
static std::string Base64EncodeUtf8(const std::string& raw) {
    static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((raw.size() + 2) / 3 * 4);
    for (size_t k = 0; k < raw.size(); k += 3) {
        DWORD v = (DWORD)(BYTE)raw[k] << 16;
        if (k + 1 < raw.size()) v |= (DWORD)(BYTE)raw[k + 1] << 8;
        if (k + 2 < raw.size()) v |= (DWORD)(BYTE)raw[k + 2];
        out += B64[(v >> 18) & 63]; out += B64[(v >> 12) & 63];
        out += (k + 1 < raw.size()) ? B64[(v >> 6) & 63] : '=';
        out += (k + 2 < raw.size()) ? B64[v & 63] : '=';
    }
    return out;
}

// 按标题子串找顶层窗口（UIA 元素无 NativeWindowHandle 时的兜底）
static HWND FindTopBySubstring(const std::wstring& sub) {
    struct Ctx { const std::wstring* s; HWND h; } ctx{ &sub, NULL };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t t[512]{};
        if (GetWindowTextW(h, t, 512) > 0 && IsWindowVisible(h) && wcsstr(t, c->s->c_str())) { c->h = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.h;
}

bool EgCmdJs(const std::string& path, const std::string& code, std::string& out) {
    if (code.empty()) { out = "usage: js \"javascript code\""; return false; }
    std::string err;
    EgLog("js: begin");
    IUIAutomationElement* el = NULL;
    IUIAutomationElement* win = NULL;
    if (path == "~") {
        // 桌面根路径：z 序枚举顶层窗口，自动定位含地址栏的浏览器窗口
        IUIAutomationElement* root = NULL;
        if (SUCCEEDED(g_uia->GetRootElement(&root)) && root) {
            IUIAutomationElement* child = NULL;
            if (SUCCEEDED(g_walker->GetFirstChildElement(root, &child)) && child) {
                while (child) {
                    CONTROLTYPEID ct = 0; child->get_CurrentControlType(&ct);
                    RECT r{};
                    child->get_CurrentBoundingRectangle(&r);
                    if (ct == UIA_WindowControlTypeId && (r.right - r.left) > 0) {
                        int v2 = 0;
                        IUIAutomationElement* probe = DfsFindRec(child, L"地址和搜索栏", 30, v2, 3000, GetTickCount() + 3000);
                        if (probe) {
                            probe->Release();
                            // 校验窗口有标题：Electron 隐藏窗/无标题窗也含地址栏元素，会误选导致标题回读为空
                            HWND hv = ElemHwnd(child);
                            bool okWin = true;
                            if (hv) {
                                HWND hTop = GetAncestor(hv, GA_ROOT) ? GetAncestor(hv, GA_ROOT) : hv;
                                wchar_t vt[64]{};
                                GetWindowTextW(hTop, vt, 64);
                                if (!vt[0]) okWin = false;
                            }
                            if (okWin) { win = child; break; } // child 引用转移给 win
                        }
                    }
                    IUIAutomationElement* next = NULL;
                    if (FAILED(g_walker->GetNextSiblingElement(child, &next))) next = NULL;
                    child->Release(); child = next;
                }
            }
            root->Release();
        }
        if (!win) { out = "no Chromium/Edge window with address bar found"; return false; }
        el = win; // 引用共享，末尾统一释放
    }
    else {
        el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
        if (!el) { out = err; return false; }
        // el 通常已是顶层 Window 元素，短路避免 GetParentElement 跨进程挂起
        CONTROLTYPEID ct0 = 0;
        el->get_CurrentControlType(&ct0);
        win = (ct0 == UIA_WindowControlTypeId || ct0 == UIA_DocumentControlTypeId)
            ? el : FindWindowAncestor(el);
        if (!win) win = el;
    }
    EgLog("js: win=%p", (void*)win);
    // 全程 UIA：SetFocus 前台化 + get_CurrentName 读标题，避免 win32 hwnd 调用挂起
    HWND hWin = ElemHwnd(win);
    EgLog("js: ElemHwnd -> %p", (void*)hWin);

    // 1. 深查定位地址栏（同时触发 Chromium a11y 树展开）
    EgLog("js: hWin=%p, searching address bar", (void*)hWin);
    int visited = 0;
    IUIAutomationElement* addr = DfsFindRec(win, L"地址和搜索栏", 30, visited, 8000, GetTickCount() + 3000);
    if (!addr) { out = "address bar not found (not a Chromium/Edge window?)"; EgLog("js: addr not found, visited=%d", visited); if (win != el) win->Release(); el->Release(); return false; }
    EgLog("js: addr found visited=%d", visited);

    // 2. 组装 javascript: URL（代码 base64 内嵌，结果写 document.title）
    std::string b64 = Base64EncodeUtf8(code);
    std::wstring url = L"javascript:void(document.title='EGJ:'+String(eval(decodeURIComponent(escape(atob(\"" +
                       EgUtf8ToWide(b64) + L"\")))))" L".slice(0,300))";

    // 0. 记录执行前标题（Enter 是否真的提交了 URL 的判据：标题必须变化且含 EGJ:）
    std::wstring preTitle;
    {
        wchar_t preT[512]{};
        HWND hTop0 = hWin ? GetAncestor(hWin, GA_ROOT) : NULL;
        GetWindowTextW(hTop0 ? hTop0 : (hWin ? hWin : NULL), preT, 512);
        preTitle = preT;
    }

    // 3~5. 每次尝试：SetValue 直写 → Invoke 聚焦 → 前台化 → SetFocus → Enter → 等标题变化
    //      Enter 提交存在下拉建议/焦点竞态，标题未变则整轮重试（最多 3 次）
    std::wstring title;
    bool executed = false;
    for (int attempt = 0; attempt < 3 && !executed; attempt++) {
        int v3 = 0;
        IUIAutomationElement* addr = DfsFindRec(win, L"地址和搜索栏", 30, v3, 8000, GetTickCount() + 3000);
        if (!addr) { EgLog("js: attempt%d addr not found", attempt); break; }
        IUIAutomationValuePattern* vp = NULL;
        if (SUCCEEDED(addr->GetCurrentPatternAs(UIA_ValuePatternId, IID_IUIAutomationValuePattern, (void**)&vp)) && vp) {
            BSTR bs = SysAllocString(url.c_str());
            HRESULT hrSet = vp->SetValue(bs);
            EgLog("js: attempt%d SetValue hr=0x%08X", attempt, hrSet);
            SysFreeString(bs);
            vp->Release();
        }
        else {
            EgLog("js: attempt%d no ValuePattern", attempt);
        }
        IUIAutomationInvokePattern* ip = NULL;
        if (SUCCEEDED(addr->GetCurrentPatternAs(UIA_InvokePatternId, IID_IUIAutomationInvokePattern, (void**)&ip)) && ip) {
            ip->Invoke();
            ip->Release();
        }
        Sleep(200);
        ForceForeground(hWin, win); // keybd_event 的 Enter 只发给系统前台窗口
        Sleep(150);
        addr->SetFocus(); // 焦点保持在地址栏
        addr->Release();
        Sleep(150);
        SendVkTap(VK_RETURN); // 下拉建议首项即输入的 javascript: URL，Enter 执行

        for (int i = 0; i < 8 && !executed; i++) {
            Sleep(400);
            wchar_t t[512]{};
            HWND hTop = hWin ? GetAncestor(hWin, GA_ROOT) : NULL;
            GetWindowTextW(hTop ? hTop : hWin, t, 512);
            std::wstring cur = t;
            if (cur.find(L"EGJ:") != std::wstring::npos && cur != preTitle) {
                title = cur; executed = true; break;
            }
            BSTR bt = NULL;
            if (SUCCEEDED(win->get_CurrentName(&bt)) && bt) {
                if (wcsstr(bt, L"EGJ:") && cur != preTitle) { title = bt; executed = true; }
                SysFreeString(bt);
            }
        }
        EgLog("js: attempt%d executed=%d", attempt, executed ? 1 : 0);
    }
    EgLog("js: final title=%S", title.c_str());
    if (win != el) win->Release();
    el->Release();
    size_t p1 = title.find(L"EGJ:");
    if (p1 == std::wstring::npos) {
        out = "js not executed: title unchanged after 3 attempts (this page may block javascript: via CSP, or the browser window lost focus)";
        return false;
    }
    std::wstring result = title.substr(p1 + 4);
    // 截掉标题后缀（多 tab: " 和另外 N 个页面..."；单 tab: " - 个人 - ..."）
    size_t cut = result.find(L" 和另外");
    if (cut == std::wstring::npos) cut = result.find(L" - 个人");
    if (cut == std::wstring::npos) cut = result.find(L" - Microsoft");
    if (cut != std::wstring::npos) result = result.substr(0, cut);
    out = EgWideToUtf8(result.c_str());
    return true;
}

// setvalue：UIA ValuePattern 直接写入元素文本（无需键盘焦点）
bool EgCmdSetValue(const std::string& path, const std::string& name, const std::string& value, std::string& out) {
    std::string err;
    IUIAutomationElement* el = NULL;
    if (name.empty()) el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    else {
        std::string sub = (path == "~") ? "~/" + name : path + "/" + name;
        el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
        if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + name, err);
    }
    if (!el) { out = err; return false; }
    IUnknown* unk = NULL;
    bool ok = false;
    if (SUCCEEDED(el->GetCurrentPattern(UIA_ValuePatternId, &unk)) && unk) {
        IUIAutomationValuePattern* p = NULL;
        unk->QueryInterface(IID_IUIAutomationValuePattern, (void**)&p); unk->Release();
        if (p) {
            std::wstring v = EgUtf8ToWide(value);
            BSTR b = SysAllocString(v.c_str());
            HRESULT hr = p->SetValue(b);
            SysFreeString(b);
            p->Release();
            if (SUCCEEDED(hr)) { out = "value set (" + value.substr(0, 64) + ")"; ok = true; }
            else { out = "SetValue failed hr=0x" + std::to_string((unsigned)hr); }
        }
    }
    else {
        out = "element has no ValuePattern (read-only control?)";
    }
    el->Release();
    return ok;
}

bool EgCmdGetImage(const std::string& path, const std::string& name, std::string& out) {
    std::string err;
    IUIAutomationElement* el = (IUIAutomationElement*)EgResolvePathUtf8(path, err);
    if (!el) { out = err; return false; }
    IUIAutomationElementArray* arr = FindImages(el);
    el->Release();
    if (!arr) { out = "no images found"; return false; }
    int cnt = 0; arr->get_Length(&cnt);
    IUIAutomationElement* target = NULL;
    for (int i = 0; i < cnt; i++) {
        IUIAutomationElement* img = NULL;
        if (SUCCEEDED(arr->GetElement(i, &img)) && img) {
            if (NameMatch(img, EgUtf8ToWide(name))) { target = img; break; }
            img->Release();
        }
    }
    arr->Release();
    if (!target) { out = "image not found: " + name; return false; }
    EgRect r = ElemRect(target);
    target->Release();
    if (r.right <= r.left || r.bottom <= r.top) { out = "image has empty rect"; return false; }
    std::wstring file;
    if (!CaptureRectToPng(r, NULL, file)) { out = "capture failed"; return false; }
    out = EgWideToUtf8(file.c_str());
    return true;
}

// ---------------- DLL 模组系统 ----------------
// 模组 dll 放在引擎同级 mods\ 目录，导出 EgModName / EgModExec。
// 引擎把底层原语（UIA 解析/Invoke/ValuePattern/真实点击/键盘/剪贴板/深搜矩形）
// 以函数指针表（EgModApi）传入；模组在引擎进程内可任意调用 Win32 API。
#include "perlucid_ipc.h"

// ---- 元素 cookie 生命周期 ----
static std::vector<IUIAutomationElement*> g_modElems;
static IUIAutomationElement* ModElem(int cookie) {
    if (cookie <= 0 || cookie > (int)g_modElems.size()) return NULL;
    return g_modElems[cookie - 1];
}
static int ModResolve(const char* pathUtf8, const char* nameUtf8) {
    std::string err;
    std::string p = pathUtf8 && *pathUtf8 ? pathUtf8 : "~";
    std::string n = nameUtf8 ? nameUtf8 : "";
    IUIAutomationElement* el = NULL;
    if (n.empty()) {
        el = (IUIAutomationElement*)EgResolvePathUtf8(p, err);
    }
    else {
        std::string sub = (p == "~") ? "~/" + n : p + "/" + n;
        el = (IUIAutomationElement*)EgResolvePathUtf8(sub, err);
        if (!el) el = (IUIAutomationElement*)EgResolvePathUtf8("~/" + n, err);
        if (!el) { // 兜底：从路径元素按名字深搜
            IUIAutomationElement* base = (IUIAutomationElement*)EgResolvePathUtf8(p, err);
            if (base) {
                el = DfsFind(base, EgUtf8ToWide(n), 5000);
                if (el != base) base->Release();
            }
        }
    }
    if (!el) { EgLog("mod: resolve fail path=%s name=%s", p.c_str(), n.c_str()); return 0; }
    g_modElems.push_back(el);
    return (int)g_modElems.size();
}
static void ModRelease(int cookie) {
    IUIAutomationElement* el = ModElem(cookie);
    if (el) { el->Release(); g_modElems[cookie - 1] = NULL; }
}
static int ModInvoke(int cookie) {
    IUIAutomationElement* el = ModElem(cookie);
    if (!el) return 0;
    std::string how;
    return UiPatternClick(el, how) ? 1 : 0;
}
static int ModSetValueW(int cookie, const wchar_t* text) {
    IUIAutomationElement* el = ModElem(cookie);
    if (!el || !text) return 0;
    IUnknown* unk = NULL;
    if (FAILED(el->GetCurrentPattern(UIA_ValuePatternId, &unk)) || !unk) return 0;
    IUIAutomationValuePattern* p = NULL;
    unk->QueryInterface(IID_IUIAutomationValuePattern, (void**)&p); unk->Release();
    if (!p) return 0;
    BSTR b = SysAllocString(text);
    HRESULT hr = p->SetValue(b);
    SysFreeString(b);
    p->Release();
    return SUCCEEDED(hr) ? 1 : 0;
}
static int ModFocusClick(int cookie) {
    IUIAutomationElement* el = ModElem(cookie);
    if (!el) return 0;
    POINT pt;
    if (!ElemCenter(el, pt)) return 0;
    // 瞬时点击：SetCursorPos + SendInput（无光标动画；QQNT 只认真实输入事件，动画纯耗时）
    SetCursorPos(pt.x, pt.y);
    MouseClick(false);
    OverlayNotifyClick(pt.x, pt.y, ElemDisplayName(el).c_str());
    return 1;
}
static int ModRect(int cookie, long* x, long* y, long* w, long* h) {
    IUIAutomationElement* el = ModElem(cookie);
    if (!el || !x || !y || !w || !h) return 0;
    EgRect r = ElemRect(el);
    *x = r.left; *y = r.top;
    *w = r.right - r.left; *h = r.bottom - r.top;
    return (*w > 0 && *h > 0) ? 1 : 0;
}
static int ModSendTextW(const wchar_t* text) {
    if (!text) return 0;
    std::vector<DWORD> held;
    SendTextSegment(text, held);
    return 1;
}
static int ModSendChordW(const wchar_t* combo) {
    if (!combo || !*combo) return 0;
    // "Ctrl+v" / "Enter" / "Ctrl+Shift+Esc"：+ 分隔；修饰键按住，最后一个键 tap 后释放修饰键
    std::vector<DWORD> mods;
    std::wstring last;
    std::wstring cur;
    for (const wchar_t* p = combo; ; p++) {
        if (*p == L'+' || *p == L'\0') {
            if (cur.empty()) { if (*p == L'\0') break; cur.clear(); continue; }
            DWORD vk = 0;
            std::wstring nextLast = cur;
            if (*p != L'\0' && ModifierVk(cur, vk)) {
                SendVk(vk, false);
                mods.push_back(vk);
            }
            else if (ModifierVk(cur, vk) && *(p + 1) == L'\0') {
                last = cur; // 末段本身是修饰键：按 tap 处理
            }
            else last = nextLast;
            cur.clear();
            if (*p == L'\0') break;
            continue;
        }
        cur += *p;
    }
    if (last.empty()) return 0;
    DWORD vk = 0;
    if (ModifierVk(last, vk) || NamedKeyVk(last, vk)) {
        SendVkTap(vk);
    }
    else if (last.size() == 1) {
        wchar_t c = towlower(last[0]);
        if (c >= L'a' && c <= L'z') SendVkTap(0x41 + (c - L'a'));
        else if (c >= L'0' && c <= L'9') SendVkTap(0x30 + (c - L'0'));
        else return 0;
    }
    else return 0;
    for (size_t j = mods.size(); j > 0; j--) SendVk(mods[j - 1], true);
    return 1;
}
static int ModClickAt(long x, long y) {
    SetCursorPos(x, y);
    MouseClick(false);
    OverlayNotifyClick(x, y, L"");
    return 1;
}
static int ModTreeFindText(const char* pathUtf8, const wchar_t* text, char* outUtf8, int cap) {
    if (!outUtf8 || cap <= 0 || !text || !*text) return 0;
    std::string err;
    IUIAutomationElement* base = (IUIAutomationElement*)EgResolvePathUtf8(pathUtf8 && *pathUtf8 ? pathUtf8 : "~", err);
    if (!base) return 0;
    // UIA 原生 FindAll：搜索在 provider（QQNT/Chromium）内部执行，免逐节点 COM 往返
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(text);
    IUIAutomationCondition* cond = NULL;
    HRESULT hr = g_uia->CreatePropertyCondition(UIA_NamePropertyId, v, &cond);
    VariantClear(&v);
    if (FAILED(hr) || !cond) { base->Release(); return 0; }
    IUIAutomationElementArray* arr = NULL;
    hr = base->FindAll(TreeScope_Descendants, cond, &arr);
    cond->Release();
    base->Release();
    if (FAILED(hr) || !arr) return 0;
    int n = 0, found = 0;
    arr->get_Length(&n);
    std::string out;
    for (int i = 0; i < n && found < 30; i++) {
        IUIAutomationElement* el = NULL;
        if (FAILED(arr->GetElement(i, &el)) || !el) continue;
        EgRect r = ElemRect(el);
        if (r.right > r.left && r.bottom > r.top) {
            char line[1024];
            std::string nm = EgWideToUtf8(ElemDisplayName(el).c_str());
            _snprintf(line, sizeof(line) - 1, "%s|%ld,%ld,%ld,%ld\n", nm.c_str(),
                      (long)r.left, (long)r.top, (long)(r.right - r.left), (long)(r.bottom - r.top));
            line[sizeof(line) - 1] = 0;
            if ((int)out.size() + (int)strlen(line) < cap - 1) { out += line; found++; }
        }
        el->Release();
    }
    arr->Release();
    snprintf(outUtf8, cap, "%s", out.c_str());
    return found;
}
static int ModClipSetW(const wchar_t* text) {
    if (!text || !OpenClipboard(NULL)) return 0;
    EmptyClipboard();
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!g) { CloseClipboard(); return 0; }
    void* p = GlobalLock(g);
    memcpy(p, text, bytes);
    GlobalUnlock(g);
    SetClipboardData(CF_UNICODETEXT, g);
    CloseClipboard();
    return 1;
}
static void ModLog(const char* utf8) { EgLog("mod: %s", utf8 ? utf8 : ""); }

// v1.1：UIA 原生 FindFirst —— 名称条件搜索在 provider（QQNT/Chromium）内部执行，
// 免去逐节点 COM 往返（QQ 巨树下 DFS 需 30-45s，FindFirst 秒级）
static int ModFindFast(const char* pathUtf8, const char* nameUtf8) {
    DWORD t0 = GetTickCount();
    std::string err;
    IUIAutomationElement* base = (IUIAutomationElement*)EgResolvePathUtf8(pathUtf8 && *pathUtf8 ? pathUtf8 : "~", err);
    if (!base) { EgLog("mod: findFast resolve fail path=%s", pathUtf8 ? pathUtf8 : "~"); return 0; }
    DWORD t1 = GetTickCount();
    if (!nameUtf8 || !*nameUtf8) { base->Release(); return 0; }
    std::wstring wname = EgUtf8ToWide(nameUtf8);
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(wname.c_str());
    IUIAutomationCondition* cond = NULL;
    HRESULT hr = g_uia->CreatePropertyCondition(UIA_NamePropertyId, v, &cond);
    VariantClear(&v);
    if (FAILED(hr) || !cond) { base->Release(); return 0; }
    IUIAutomationElement* found = NULL;
    hr = base->FindFirst(TreeScope_Descendants, cond, &found);
    cond->Release();
    base->Release();
    EgLog("mod: findFast '%s' resolve=%dms find=%dms hit=%d", nameUtf8, t1 - t0, GetTickCount() - t1, found ? 1 : 0);
    if (!found) return 0;
    g_modElems.push_back(found);
    return (int)g_modElems.size();
}

static const EgModApi g_modApi = {
    1, ModResolve, ModRelease, ModInvoke, ModSetValueW, ModFocusClick, ModRect,
    ModSendTextW, ModSendChordW, ModClickAt, ModTreeFindText, ModClipSetW, ModLog,
    ModFindFast
};

// ---- DLL 加载 ----
struct EgModDll { std::wstring name; HMODULE h; EgModExecFn exec; };
static std::vector<EgModDll> g_modDlls;
static bool g_modDllsLoaded = false;

static bool LoadOneModDll(const std::wstring& full, const wchar_t* display) {
    HMODULE h = LoadLibraryW(full.c_str());
    if (!h) { EgLog("mod: LoadLibrary fail %S", display); return false; }
    EgModNameFn nameFn = (EgModNameFn)GetProcAddress(h, "EgModName");
    EgModExecFn execFn = (EgModExecFn)GetProcAddress(h, "EgModExec");
    if (!nameFn || !execFn) {
        EgLog("mod: missing exports %S", display);
        FreeLibrary(h);
        return false;
    }
    EgModDll m; m.name = nameFn(); m.h = h; m.exec = execFn;
    EgLog("mod: loaded dll mod '%S' (%S)", m.name.c_str(), display);
    g_modDlls.push_back(m);
    return true;
}

// 扫描引擎同级 mods\ 目录：顶层 *.dll + 每个子文件夹内的 *.dll（每模组一个文件夹的组织方式）
static void LoadModDlls() {
    g_modDllsLoaded = true;
    wchar_t dir[MAX_PATH]; GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t* slash = wcsrchr(dir, L'\\'); if (slash) *slash = 0;
    std::wstring base = std::wstring(dir) + L"\\mods";
    CreateDirectoryW(base.c_str(), NULL);
    WIN32_FIND_DATAW fd{};
    // 顶层 dll
    wchar_t mask[MAX_PATH]; _snwprintf(mask, MAX_PATH - 1, L"%s\\*.dll", base.c_str());
    HANDLE hf = FindFirstFileW(mask, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            LoadOneModDll(base + L"\\" + fd.cFileName, fd.cFileName);
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    // 子文件夹内的 dll
    wchar_t dmask[MAX_PATH]; _snwprintf(dmask, MAX_PATH - 1, L"%s\\*", base.c_str());
    hf = FindFirstFileW(dmask, &fd);
    if (hf == INVALID_HANDLE_VALUE) { if (g_modDlls.empty()) EgLog("mod: no dll mods"); return; }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring sub = base + L"\\" + fd.cFileName;
        wchar_t smask[MAX_PATH]; _snwprintf(smask, MAX_PATH - 1, L"%s\\*.dll", sub.c_str());
        WIN32_FIND_DATAW sfd{};
        HANDLE shf = FindFirstFileW(smask, &sfd);
        if (shf == INVALID_HANDLE_VALUE) continue;
        do {
            if (sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t disp[MAX_PATH]; _snwprintf(disp, MAX_PATH - 1, L"%s\\%s", fd.cFileName, sfd.cFileName);
            LoadOneModDll(sub + L"\\" + sfd.cFileName, disp);
        } while (FindNextFileW(shf, &sfd));
        FindClose(shf);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    if (g_modDlls.empty()) EgLog("mod: no dll mods");
}
static void EnsureModDlls() { if (!g_modDllsLoaded) LoadModDlls(); }

bool EgCmdModList(std::string& out) {
    EnsureModDlls();
    if (g_modDlls.empty()) { out = "(no dll mods in mods\\*.dll)"; return true; }
    for (auto& m : g_modDlls) out += EgWideToUtf8(m.name.c_str()) + "\r\n";
    return true;
}
bool EgCmdModExec(const std::string& modName, const std::string& payload, std::string& out) {
    EnsureModDlls();
    EgModDll* m = NULL;
    for (auto& d : g_modDlls)
        if (_wcsicmp(d.name.c_str(), EgUtf8ToWide(modName).c_str()) == 0) { m = &d; break; }
    if (!m) { out = "ERR:nosuchmod"; return false; }
    // payload: "宏\x1F参数1\x1F参数2..."（UTF-8）
    std::vector<std::wstring> fields;
    {
        std::string cur;
        for (char c : payload) {
            if (c == '\x1F') { fields.push_back(EgUtf8ToWide(cur)); cur.clear(); }
            else cur += c;
        }
        fields.push_back(EgUtf8ToWide(cur));
    }
    std::wstring macro = fields.empty() ? L"" : fields[0];
    std::vector<const wchar_t*> argv;
    for (size_t i = 1; i < fields.size(); i++) argv.push_back(fields[i].c_str());
    char buf[8192] = "";
    EgLog("mod: exec '%S' '%S' argc=%d", m->name.c_str(), macro.c_str(), (int)argv.size());
    int r = m->exec(macro.c_str(), (int)argv.size(), argv.data(), &g_modApi, buf, sizeof(buf));
    EgLog("mod: exec done r=%d out=%.40s", r, buf);
    out = buf;
    return r != 0;
}
