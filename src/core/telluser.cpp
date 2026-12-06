// telluser：agent → 用户 的 markdown 消息窗口 v2（交互式）
// 圆角深色面板，整窗可拖动（HTCAPTION），右下角可拖拽调整大小（HTBOTTOMRIGHT），
// 滚轮滚动长内容。WS_EX_NOACTIVATE 不抢焦点（Win10+ 悬停滚轮默认可达）。
// 引擎进程运行期间存活，进程退出即消失。
// 支持：# ## ### 标题、- / * 列表、**加粗**、`代码`、\n 换行。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <wtypes.h>
#ifndef PROPID
typedef ULONG PROPID;
#endif
#include <gdiplus.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>
#include "telluser.h"
#include "screen.h"
#include "uia_engine.h"

#define TU_DEFAULT_W 480
#define TU_DEFAULT_H 320
#define TU_MARGIN    18
#define TU_HEADER_H  44
#define TU_RADIUS    12.0f
#define TU_RESIZE_Z  24    // 右下角调整大小热区
#define TU_DOC_MAX   6000  // 文档位图高度上限（超出截断）

static HWND g_tu = NULL;
static HANDLE g_thread = NULL, g_evt = NULL, g_exitEvt = NULL;
static CRITICAL_SECTION g_cs;
static bool g_csInit = false;
static std::wstring g_pending;
static std::wstring g_text; // 当前消息（窗口线程独占）

// 视口/文档状态（窗口线程独占）
static int g_viewW = TU_DEFAULT_W, g_viewH = TU_DEFAULT_H;
static int g_docW = 0, g_docH = 0;
static void* g_docBits = NULL;
static HBITMAP g_docDib = NULL;
static HDC g_docDc = NULL;
static int g_scrollY = 0;

// ---------------- 字体 ----------------
static Gdiplus::Font* FBody() { static Gdiplus::Font f(L"Microsoft YaHei UI", 12.5f); return &f; }
static Gdiplus::Font* FBold() { static Gdiplus::Font f(L"Microsoft YaHei UI", 12.5f, Gdiplus::FontStyleBold); return &f; }
static Gdiplus::Font* FH1()   { static Gdiplus::Font f(L"Microsoft YaHei UI", 19.0f, Gdiplus::FontStyleBold); return &f; }
static Gdiplus::Font* FH2()   { static Gdiplus::Font f(L"Microsoft YaHei UI", 16.0f, Gdiplus::FontStyleBold); return &f; }
static Gdiplus::Font* FH3()   { static Gdiplus::Font f(L"Microsoft YaHei UI", 14.0f, Gdiplus::FontStyleBold); return &f; }
static Gdiplus::Font* FCode() { static Gdiplus::Font f(L"Consolas", 12.5f); return &f; }

// ---------------- 行内 markdown 解析：**加粗** 与 `代码` ----------------
struct Seg { std::wstring text; bool bold; bool code; };

static std::vector<Seg> ParseInline(const std::wstring& s) {
    std::vector<Seg> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t a = s.find(L'`', pos);
        if (a == std::wstring::npos) { if (pos < s.size()) out.push_back({ s.substr(pos), false, false }); break; }
        if (a > pos) out.push_back({ s.substr(pos, a - pos), false, false });
        size_t b = s.find(L'`', a + 1);
        if (b == std::wstring::npos) { out.push_back({ s.substr(a), false, false }); break; }
        if (b > a + 1) out.push_back({ s.substr(a + 1, b - a - 1), false, true });
        pos = b + 1;
    }
    std::vector<Seg> out2;
    for (auto& sg : out) {
        if (sg.code) { out2.push_back(sg); continue; }
        size_t p2 = 0;
        while (p2 <= sg.text.size()) {
            size_t a = sg.text.find(L"**", p2);
            if (a == std::wstring::npos) { if (p2 < sg.text.size()) out2.push_back({ sg.text.substr(p2), false, false }); break; }
            if (a > p2) out2.push_back({ sg.text.substr(p2, a - p2), false, false });
            size_t b = sg.text.find(L"**", a + 2);
            if (b == std::wstring::npos) { out2.push_back({ sg.text.substr(a), false, false }); break; }
            if (b > a + 2) out2.push_back({ sg.text.substr(a + 2, b - a - 2), true, false });
            p2 = b + 2;
        }
    }
    return out2;
}

// ---------------- 块级解析 ----------------
enum BKind { BK_BODY = 0, BK_H1, BK_H2, BK_H3, BK_BULLET, BK_BLANK };
struct Block { BKind kind; std::vector<Seg> segs; };

static std::vector<Block> ParseBlocks(const std::wstring& text) {
    std::vector<Block> bs;
    size_t pos = 0;
    for (;;) {
        size_t nl = text.find(L'\n', pos);
        std::wstring line = text.substr(pos, (nl == std::wstring::npos ? text.size() : nl) - pos);
        Block b{}; b.kind = BK_BODY;
        if (line.empty()) b.kind = BK_BLANK;
        else if (line.compare(0, 4, L"### ") == 0) { b.kind = BK_H3; b.segs = ParseInline(line.substr(4)); }
        else if (line.compare(0, 3, L"## ") == 0)  { b.kind = BK_H2; b.segs = ParseInline(line.substr(3)); }
        else if (line.compare(0, 2, L"# ") == 0)   { b.kind = BK_H1; b.segs = ParseInline(line.substr(2)); }
        else if (line.compare(0, 2, L"- ") == 0 || line.compare(0, 2, L"* ") == 0) { b.kind = BK_BULLET; b.segs = ParseInline(line.substr(2)); }
        else b.segs = ParseInline(line);
        bs.push_back(b);
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    return bs;
}

// ---------------- 字符宽度缓存（按字体档位） ----------------
static std::map<int, float> s_wCache[6];
static int FontIdx(Gdiplus::Font* f) {
    if (f == FBody()) return 0;
    if (f == FBold()) return 1;
    if (f == FH1()) return 2;
    if (f == FH2()) return 3;
    if (f == FH3()) return 4;
    return 5; // code
}

// 逐字符排版（自动换行，跨 seg 接续 x），返回结束 y
static float LayoutSegs(Gdiplus::Graphics& g, const std::vector<Seg>& segs,
                        Gdiplus::Font* baseFont, float x0, float right, float y,
                        float lineH, bool draw) {
    float x = x0; // 跨 seg 接续（同一行的正文/加粗/代码连续排列）
    for (auto& sg : segs) {
        Gdiplus::Font* f = sg.code ? FCode() : (sg.bold ? FBold() : baseFont);
        Gdiplus::SolidBrush br(sg.code ? Gdiplus::Color(255, 150, 220, 170)
                                       : Gdiplus::Color(255, 226, 231, 240));
        std::map<int, float>& cache = s_wCache[FontIdx(f)];
        wchar_t buf[2] = { 0, 0 };
        Gdiplus::RectF lay(0, 0, 10000, 1000), m;
        for (wchar_t c : sg.text) {
            if (c == L'\r') continue;
            auto it = cache.find((int)c);
            float cw;
            if (it != cache.end()) cw = it->second;
            else {
                buf[0] = c;
                g.MeasureString(buf, 1, f, lay, &m);
                cw = m.Width;
                cache[(int)c] = cw;
            }
            if (x + cw > right && x > x0) { x = x0; y += lineH; } // 换行
            if (draw) {
                if (sg.code) {
                    Gdiplus::SolidBrush cb(Gdiplus::Color(255, 34, 40, 52));
                    g.FillRectangle(&cb, x - 1.0f, y - 2.0f, cw + 2.0f, lineH);
                }
                buf[0] = c;
                g.DrawString(buf, 1, f, Gdiplus::PointF(x, y), &br);
            }
            x += cw;
        }
    }
    return y + lineH;
}

// 排版正文到文档缓冲（draw=false 只算高度）。返回内容底部 y
static float LayoutDoc(Gdiplus::Graphics& g, bool draw, int W) {
    float y = 0;
    float left = (float)TU_MARGIN, right = (float)(W - TU_MARGIN);
    for (auto& b : ParseBlocks(g_text)) {
        if (draw && y > TU_DOC_MAX - 30.0f) { // 超高截断
            Gdiplus::SolidBrush eb(Gdiplus::Color(200, 150, 158, 170));
            g.DrawString(L"…", 1, FBody(), Gdiplus::PointF(left, y), &eb);
            break;
        }
        switch (b.kind) {
        case BK_BLANK: y += 8; continue;
        case BK_H1: y = LayoutSegs(g, b.segs, FH1(), left, right, y, 36, draw) + 6; break;
        case BK_H2: y = LayoutSegs(g, b.segs, FH2(), left, right, y, 30, draw) + 4; break;
        case BK_H3: y = LayoutSegs(g, b.segs, FH3(), left, right, y, 26, draw) + 3; break;
        case BK_BULLET: {
            if (draw) {
                Gdiplus::SolidBrush db(Gdiplus::Color(255, 70, 230, 120));
                g.FillEllipse(&db, (Gdiplus::REAL)(left + 3.0f), (Gdiplus::REAL)(y + 8.0f), 6.0f, 6.0f);
            }
            y = LayoutSegs(g, b.segs, FBody(), left + 16, right, y, 21, draw);
            break;
        }
        default: y = LayoutSegs(g, b.segs, FBody(), left, right, y, 21, draw);
        }
    }
    return y;
}

// 重排文档位图（宽度 = 视口宽）。返回 false = 位图不可用
static bool BuildDoc(HDC measureDc) {
    Gdiplus::Graphics mg(measureDc);
    float needY = LayoutDoc(mg, false, g_viewW) + TU_MARGIN;
    int needH = (int)needY;
    if (needH > TU_DOC_MAX) needH = TU_DOC_MAX;
    if (needH < 40) needH = 40;
    if (g_docDib && g_docW == g_viewW && g_docH == needH) return true;
    if (g_docDib) { DeleteObject(g_docDib); g_docDib = NULL; g_docBits = NULL; }
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = g_viewW; bi.bV5Height = -needH;
    bi.bV5Planes = 1; bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    g_docDib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &g_docBits, NULL, 0);
    if (!g_docDib || !g_docBits) { g_docW = g_docH = 0; return false; }
    SelectObject(g_docDc, g_docDib);
    g_docW = g_viewW; g_docH = needH;
    memset(g_docBits, 0, (size_t)g_docW * g_docH * 4);
    Gdiplus::Graphics g(g_docDc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    Gdiplus::SolidBrush bg(Gdiplus::Color(255, 13, 15, 20)); // 内容底色（不透明，与面板一致）
    g.FillRectangle(&bg, 0, 0, g_docW, g_docH);
    LayoutDoc(g, true, g_docW);
    // 预乘（bg 已不透明，只有代码底/文字带 alpha）
    BYTE* p = (BYTE*)g_docBits;
    for (int i = 0; i < g_docW * g_docH; i++, p += 4) {
        p[0] = (BYTE)(p[0] * p[3] / 255);
        p[1] = (BYTE)(p[1] * p[3] / 255);
        p[2] = (BYTE)(p[2] * p[3] / 255);
    }
    return true;
}

static void ClampScroll() {
    int maxScroll = g_docH - (g_viewH - TU_HEADER_H);
    if (maxScroll < 0) maxScroll = 0;
    if (g_scrollY > maxScroll) g_scrollY = maxScroll;
    if (g_scrollY < 0) g_scrollY = 0;
}

// 视口 DIB
static void* g_viewBits = NULL;
static HBITMAP g_viewDib = NULL;
static HDC g_viewDc = NULL;

static void RenderView(HDC measureDc) {
    // 确保视口位图尺寸
    static int vw = 0, vh = 0;
    if (!g_viewDib || vw != g_viewW || vh != g_viewH) {
        if (g_viewDib) { DeleteObject(g_viewDib); g_viewDib = NULL; g_viewBits = NULL; }
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = g_viewW; bi.bV5Height = -g_viewH;
        bi.bV5Planes = 1; bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
        g_viewDib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &g_viewBits, NULL, 0);
        if (!g_viewDib || !g_viewBits) return;
        SelectObject(g_viewDc, g_viewDib);
        vw = g_viewW; vh = g_viewH;
    }
    memset(g_viewBits, 0, (size_t)g_viewW * g_viewH * 4);
    Gdiplus::Graphics g(g_viewDc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);

    // 圆角面板（圆角外保持透明）
    Gdiplus::GraphicsPath pth;
    Gdiplus::REAL rr = TU_RADIUS, W = (Gdiplus::REAL)g_viewW, H = (Gdiplus::REAL)g_viewH;
    pth.AddArc((Gdiplus::REAL)0, (Gdiplus::REAL)0, rr * 2, rr * 2, (Gdiplus::REAL)180, (Gdiplus::REAL)90);
    pth.AddArc(W - rr * 2, (Gdiplus::REAL)0, rr * 2, rr * 2, (Gdiplus::REAL)270, (Gdiplus::REAL)90);
    pth.AddArc(W - rr * 2, H - rr * 2, rr * 2, rr * 2, (Gdiplus::REAL)0, (Gdiplus::REAL)90);
    pth.AddArc((Gdiplus::REAL)0, H - rr * 2, rr * 2, rr * 2, (Gdiplus::REAL)90, (Gdiplus::REAL)90);
    pth.CloseFigure();
    Gdiplus::SolidBrush bg(Gdiplus::Color(246, 13, 15, 20));
    g.FillPath(&bg, &pth);
    g.SetClip(&pth);

    // 固定标题条：绿点 + "Perlucid Agent" + 分隔线
    Gdiplus::SolidBrush dot(Gdiplus::Color(255, 70, 230, 120));
    g.FillEllipse(&dot, (Gdiplus::REAL)TU_MARGIN, 15.0f, 10.0f, 10.0f);
    Gdiplus::Font fTitle(L"Microsoft YaHei UI", 11.0f, Gdiplus::FontStyleBold);
    Gdiplus::SolidBrush tb(Gdiplus::Color(220, 160, 210, 180));
    g.DrawString(L"Perlucid Agent", 13, &fTitle, Gdiplus::PointF((Gdiplus::REAL)TU_MARGIN + 16.0f, 11.0f), &tb);
    Gdiplus::Pen sep(Gdiplus::Color(120, 70, 78, 92), 1.0f);
    g.DrawLine(&sep, 0.0f, (Gdiplus::REAL)TU_HEADER_H - 8, W, (Gdiplus::REAL)TU_HEADER_H - 8);

    // 内容区：从文档位图取滚动切片
    if (g_docBits && g_docW) {
        Gdiplus::Bitmap doc(g_docW, g_docH, g_docW * 4, PixelFormat32bppPARGB, (BYTE*)g_docBits);
        int contentH = g_viewH - TU_HEADER_H;
        int sy = g_scrollY;
        if (sy > g_docH) sy = g_docH;
        int sliceH = contentH;
        if (sy + sliceH > g_docH) sliceH = g_docH - sy;
        if (sliceH > 0) {
            Gdiplus::RectF dst(0, (Gdiplus::REAL)TU_HEADER_H, (Gdiplus::REAL)g_viewW, (Gdiplus::REAL)sliceH);
            g.DrawImage(&doc, dst, 0, sy, g_viewW, sliceH, Gdiplus::UnitPixel);
        }
        // 滚动条（内容超高时显示）
        int maxScroll = g_docH - contentH;
        if (maxScroll > 0) {
            float trackH = (float)contentH - 8;
            float thumbH = trackH * (float)contentH / g_docH;
            if (thumbH < 24) thumbH = 24;
            float thumbY = TU_HEADER_H + 4 + (trackH - thumbH) * ((float)g_scrollY / maxScroll);
            Gdiplus::SolidBrush th(Gdiplus::Color(150, 160, 170, 185));
            Gdiplus::SolidBrush tr(Gdiplus::Color(60, 255, 255, 255));
            g.FillRectangle(&tr, W - 5.0f, (Gdiplus::REAL)TU_HEADER_H + 4, 3.0f, trackH);
            g.FillRectangle(&th, W - 6.0f, thumbY, 5.0f, thumbH);
        }
    }
    g.ResetClip();

    // 预乘 + 上屏
    BYTE* p = (BYTE*)g_viewBits;
    for (int i = 0; i < g_viewW * g_viewH; i++, p += 4) {
        p[0] = (BYTE)(p[0] * p[3] / 255);
        p[1] = (BYTE)(p[1] * p[3] / 255);
        p[2] = (BYTE)(p[2] * p[3] / 255);
    }
    POINT dst = { 0, 0 }, src = { 0, 0 };
    SIZE sz = { g_viewW, g_viewH };
    HDC sdc = GetDC(NULL);
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_tu, sdc, NULL, &sz, g_viewDc, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, sdc);
}

// ---------------- 窗口过程：拖动 / 调整大小 / 滚轮 ----------------
static LRESULT CALLBACK TuWndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) }; // 屏幕坐标
        RECT rc;
        GetWindowRect(h, &rc);
        if (rc.right - pt.x <= TU_RESIZE_Z && rc.bottom - pt.y <= TU_RESIZE_Z)
            return HTBOTTOMRIGHT; // 系统调整大小
        return HTCAPTION;         // 其余区域整窗拖动
    }
    case WM_MOUSEWHEEL: {
        g_scrollY -= ((short)HIWORD(w)) / 2; // 每格 60px
        ClampScroll();
        if (g_docBits) RenderView(NULL);
        return 0;
    }
    case WM_SIZE: {
        int nw = LOWORD(l), nh = HIWORD(l);
        if (nw > 100 && nh > 60) {
            bool widthChanged = (nw != g_viewW);
            g_viewW = nw; g_viewH = nh;
            g_scrollY = 0;
            if (widthChanged && g_docDc) BuildDoc(g_docDc); // 宽度变化需重排
            ClampScroll();
        }
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)l;
        mmi->ptMinTrackSize = { 320, 180 };
        mmi->ptMaxTrackSize = { GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        return 0;
    }
    case WM_DESTROY: return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

static DWORD WINAPI TellUserThread(LPVOID) {
    GdipEnsureStarted();
    WNDCLASSW wc{};
    wc.lpfnWndProc = TuWndProc;
    wc.lpszClassName = L"PerlucidTellUser";
    wc.hInstance = GetModuleHandleW(NULL);
    RegisterClassW(&wc);
    g_tu = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP | WS_THICKFRAME,
        -32000, -32000, g_viewW, g_viewH, NULL, NULL, wc.hInstance, NULL);
    if (!g_tu) { EgLog("telluser: window create failed"); return 1; }

    // 测量用 1x1 DC
    HDC mDc = CreateCompatibleDC(NULL);
    BITMAPV5HEADER mh{};
    mh.bV5Size = sizeof(mh); mh.bV5Width = 1; mh.bV5Height = -1;
    mh.bV5Planes = 1; mh.bV5BitCount = 32;
    mh.bV5Compression = BI_BITFIELDS;
    mh.bV5RedMask = 0x00FF0000; mh.bV5GreenMask = 0x0000FF00; mh.bV5BlueMask = 0x000000FF; mh.bV5AlphaMask = 0xFF000000;
    void* mbits = NULL;
    HBITMAP mdib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&mh, DIB_RGB_COLORS, &mbits, NULL, 0);
    if (mdib) SelectObject(mDc, mdib);
    g_docDc = CreateCompatibleDC(NULL);
    g_viewDc = CreateCompatibleDC(NULL);

    for (;;) {
        // 事件 + 窗口消息双等待（必须泵消息：点击/拖动/滚轮都靠窗口过程处理，否则假死崩溃）
        HANDLE hs2[2] = { g_evt, g_exitEvt };
        DWORD w = MsgWaitForMultipleObjects(2, hs2, FALSE, INFINITE, QS_ALLINPUT);
        if (w == WAIT_OBJECT_0 + 1) break;
        if (w == WAIT_OBJECT_0 + 2) {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) goto out;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            continue;
        }
        if (w != WAIT_OBJECT_0) continue;
        {
            EnterCriticalSection(&g_cs);
            g_text = g_pending;
            g_pending.clear();
            LeaveCriticalSection(&g_cs);
        }
        if (g_text.empty()) continue;
        g_scrollY = 0;
        if (!BuildDoc(mDc)) continue;
        ClampScroll();
        RenderView(mDc);
        // 右下角定位（任务栏上方）
        int sx = GetSystemMetrics(SM_CXSCREEN) - g_viewW - 20;
        int sy = GetSystemMetrics(SM_CYSCREEN) - g_viewH - 64;
        SetWindowPos(g_tu, NULL, sx, sy, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(g_tu, SW_SHOWNOACTIVATE);
        EgLog("telluser: message shown");
    }
out:
    return 0;
}

void TellUserStart() {
    if (g_thread) return;
    if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = true; }
    g_evt = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_exitEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_thread = CreateThread(NULL, 0, TellUserThread, NULL, 0, NULL);
}

void TellUserShow(const char* utf8) {
    if (!utf8 || !*utf8) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    std::wstring w(n, 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
    if (!w.empty() && w.back() == L'\0') w.pop_back();
    if (!g_thread || !g_evt) return;
    EnterCriticalSection(&g_cs);
    g_pending = w;
    LeaveCriticalSection(&g_cs);
    SetEvent(g_evt);
}

bool EgCmdTellUser(const char* utf8, std::string& out) {
    if (!utf8 || !*utf8) { out = "empty message"; return false; }
    TellUserStart();
    TellUserShow(utf8);
    out = "[OK] message shown to user";
    return true;
}
