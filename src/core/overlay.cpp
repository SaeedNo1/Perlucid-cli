// 装饰性光标覆盖层实现 v4（事件驱动，无消息循环/Timer，避免线程静默死亡）
// 虚拟光标随引擎进程常驻（进程运行即显示，进程退出即消失）；操作时光标从上次位置
// 平滑飞到新目标；拖动变白。屏幕四周绿色光晕（全屏点击穿透层）同步表示 GUI 正被 agent 使用
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtypes.h>
#ifndef PROPID
typedef ULONG PROPID;
#endif
#include <gdiplus.h>
#include <stdio.h>
#include <string>
#include "overlay.h"
#include "screen.h"
#include "uia_engine.h"

#define OV_W 560
#define OV_H 300
#define T_MOVE      300
#define T_PRESS     280
#define T_HOLD      700
#define T_LABELFADE 300

enum Phase { P_NONE = 0, P_MOVE, P_PRESS, P_HOLD };

struct AnimJob {
    long sx, sy, tx, ty;
    bool drag;
    std::wstring name;
};

static HWND g_ov = NULL;
static HANDLE g_thread = NULL;
static HANDLE g_evt = NULL;          // 新任务事件
static CRITICAL_SECTION g_cs;
static bool g_csInit = false;
static AnimJob* g_pending = NULL;    // 待处理任务（引擎线程写）
static volatile LONG g_exit = 0;

// 动画状态（动画线程独占）
static AnimJob*  s_job = NULL;
static int    s_phase = P_NONE;
static DWORD  s_pt0 = 0;
static float  s_curX = 0, s_curY = 0, s_startX = 0, s_startY = 0;
static bool   s_visible = false, s_white = false, s_firstShow = false;

static double Smooth(double t) { return t * t * (3.0 - 2.0 * t); }

static void DrawArrow(Gdiplus::Graphics& g, float x, float y, float scale, bool white, int alpha) {
    Gdiplus::PointF pts[] = {
        Gdiplus::PointF(0, 0), Gdiplus::PointF(0, 26), Gdiplus::PointF(6, 20),
        Gdiplus::PointF(10, 30), Gdiplus::PointF(14, 28), Gdiplus::PointF(10, 19),
        Gdiplus::PointF(17, 19)
    };
    Gdiplus::Matrix sm;
    sm.Translate(x + 2.5f * scale, y + 3.5f * scale);
    sm.Scale(scale, scale);
    g.SetTransform(&sm);
    Gdiplus::SolidBrush shadow(Gdiplus::Color((int)(alpha * 0.4), 0, 0, 0));
    g.FillPolygon(&shadow, pts, 7);
    Gdiplus::Matrix m;
    m.Translate(x, y);
    m.Scale(scale, scale);
    g.SetTransform(&m);
    Gdiplus::LinearGradientBrush body(
        Gdiplus::PointF(0, 0), Gdiplus::PointF(16, 32),
        white ? Gdiplus::Color(255, 245, 248, 252) : Gdiplus::Color(255, 24, 26, 32),
        white ? Gdiplus::Color(255, 150, 158, 172) : Gdiplus::Color(255, 70, 76, 88));
    g.FillPolygon(&body, pts, 7);
    Gdiplus::Pen hl(white ? Gdiplus::Color((int)(alpha * 0.9), 255, 255, 255)
                          : Gdiplus::Color((int)(alpha * 0.85), 210, 216, 226), 1.6f);
    g.DrawLine(&hl, Gdiplus::PointF(2.5f, 4), Gdiplus::PointF(2.5f, 22));
    Gdiplus::Pen edge(white ? Gdiplus::Color(alpha, 120, 128, 142)
                            : Gdiplus::Color(alpha, 225, 230, 240), 1.2f);
    g.DrawPolygon(&edge, pts, 7);
    g.ResetTransform();
}

static void RenderFrame(HDC memDc, void* bits, long ox, long oy,
                        float ringT, float labelAlpha) {
    memset(bits, 0, OV_W * OV_H * 4);
    {
        Gdiplus::Graphics g(memDc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
        float lx = s_curX - ox, ly = s_curY - oy;
        bool dragging = s_white;

        if (s_job && s_job->drag) {
            Gdiplus::Pen trail(Gdiplus::Color(120, 190, 198, 210), 2.0f);
            trail.SetDashStyle(Gdiplus::DashStyleDash);
            g.DrawLine(&trail, lx, ly + 14,
                       (float)(s_job->sx - ox), (float)(s_job->sy - oy + 14));
        }
        if (ringT >= 0 && ringT < 1) {
            float r = 4 + 26 * ringT;
            int ra = (int)(200 * (1 - ringT));
            Gdiplus::Pen ring(Gdiplus::Color(ra, 230, 238, 250), 2.4f);
            g.DrawEllipse(&ring, lx, ly + 12, r, r);
            Gdiplus::Pen ring2(Gdiplus::Color(ra / 2, 180, 190, 205), 1.2f);
            g.DrawEllipse(&ring2, lx, ly + 12, r * 0.6f, r * 0.6f);
        }
        DrawArrow(g, lx, ly, 1.25f, dragging, 255);

        if (labelAlpha > 0.02f && s_job && !s_job->name.empty()) {
            std::wstring tag = s_job->drag ? L"Drag: " : L"Click: ";
            std::wstring nm = s_job->name;
            if (nm.size() > 42) nm = nm.substr(0, 42) + L"…";
            tag += nm;
            Gdiplus::Font font(L"Microsoft YaHei UI", 10.5f);
            Gdiplus::SolidBrush txtB(Gdiplus::Color((int)(labelAlpha * 245), 240, 243, 250));
            Gdiplus::RectF layout(0, 0, 2000, 60);
            Gdiplus::RectF bound;
            g.MeasureString(tag.c_str(), (int)tag.size(), &font, layout, &bound);
            float bw = bound.Width + 22, bh = bound.Height + 10;
            float bx = lx + 20, by = ly + 22;
            if (bx + bw > OV_W) bx = lx - bw - 8;
            if (by + bh > OV_H) by = ly - bh - 6;
            Gdiplus::SolidBrush bg(Gdiplus::Color((int)(labelAlpha * 210), 12, 14, 18));
            Gdiplus::Pen pen(Gdiplus::Color((int)(labelAlpha * 200), 168, 176, 192), 1.2f);
            Gdiplus::REAL rr = 7;
            Gdiplus::GraphicsPath pth;
            pth.AddArc(bx, by, rr * 2, rr * 2, 180, 90);
            pth.AddArc(bx + bw - rr * 2, by, rr * 2, rr * 2, 270, 90);
            pth.AddArc(bx + bw - rr * 2, by + bh - rr * 2, rr * 2, rr * 2, 0, 90);
            pth.AddArc(bx, by + bh - rr * 2, rr * 2, rr * 2, 90, 90);
            pth.CloseFigure();
            g.FillPath(&bg, &pth);
            g.DrawPath(&pen, &pth);
            Gdiplus::SolidBrush dot(Gdiplus::Color((int)(labelAlpha * 230), 205, 212, 225));
            g.FillEllipse(&dot, bx + 8, by + bh / 2 - 3.0f, 6.0f, 6.0f);
            Gdiplus::PointF tpos(bx + 18, by + 4);
            g.DrawString(tag.c_str(), (int)tag.size(), &font, tpos, &txtB);
        }
    }
    BYTE* p = (BYTE*)bits;
    for (int i = 0; i < OV_W * OV_H; i++, p += 4) {
        p[0] = (BYTE)(p[0] * p[3] / 255);
        p[1] = (BYTE)(p[1] * p[3] / 255);
        p[2] = (BYTE)(p[2] * p[3] / 255);
    }
}

static void Present(HDC memDc, void* bits, long ox, long oy, float global) {
    POINT ptDst = { ox, oy };
    POINT ptSrc = { 0, 0 };
    SIZE size = { OV_W, OV_H };
    HDC sdc = GetDC(NULL);
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, (BYTE)(global * 255), AC_SRC_ALPHA };
    if (!UpdateLayeredWindow(g_ov, sdc, &ptDst, &size, memDc, &ptSrc, 0, &bf, ULW_ALPHA)) {
        char b[96]; snprintf(b, 96, "overlay: ULW failed gle=%lu phase=%d", GetLastError(), s_phase);
        EgLog(b);
    }
    ReleaseDC(NULL, sdc);
}

// 一帧推进+渲染。返回 false = 已静止（窗口常驻显示最后一帧，随引擎进程存活）
static bool Tick(HDC memDc, void* bits) {
    if (s_phase == P_NONE || !s_job) return false;
    DWORD now = GetTickCount();
    DWORD e = now - s_pt0;
    float ringT = -1, labelAlpha = 0, global = 1;

    long minX = s_job->sx, minY = s_job->sy, maxX = s_job->sx, maxY = s_job->sy;
    if (s_job->drag) {
        if (s_job->tx < minX) minX = s_job->tx;
        if (s_job->ty < minY) minY = s_job->ty;
        if (s_job->tx > maxX) maxX = s_job->tx;
        if (s_job->ty > maxY) maxY = s_job->ty;
    }
    long ox = minX - OV_W / 2, oy = minY - OV_H / 2;

    switch (s_phase) {
    case P_MOVE: {
        double k = Smooth((double)e / T_MOVE); if (k > 1) k = 1;
        s_curX = s_startX + (s_job->sx - s_startX) * (float)k;
        s_curY = s_startY + (s_job->sy - s_startY) * (float)k;
        if (s_firstShow) global = (e < T_MOVE / 2) ? (float)e * 2 / T_MOVE : 1.0f;
        if (e >= (DWORD)T_MOVE) { s_phase = P_PRESS; s_pt0 = now; }
        break;
    }
    case P_PRESS:
        ringT = (float)e / T_PRESS;
        if (e >= (DWORD)T_PRESS) { s_phase = P_HOLD; s_pt0 = now; }
        break;
    case P_HOLD:
        if (e < T_HOLD) { ringT = 1.0f; labelAlpha = 1.0f; }
        else if (e < T_HOLD + T_LABELFADE) {
            ringT = 1.0f;
            labelAlpha = 1.0f - (float)(e - T_HOLD) / T_LABELFADE;
        }
        else {
            // 驻留：渲染最终静止帧（无标签/无环）后停止推进；光标常驻不淡出
            RenderFrame(memDc, bits, ox, oy, -1, 0);
            Present(memDc, bits, ox, oy, 1.0f);
            s_phase = P_NONE;
            EgLog("overlay: settled (persistent)");
            return false;
        }
        break;
    }

    RenderFrame(memDc, bits, ox, oy, ringT, labelAlpha * global);
    Present(memDc, bits, ox, oy, global);
    return true;
}

// 绿色光晕：沿虚拟屏幕四边的渐变发光带（预乘 alpha BGRA），一次绘制常驻显示
static void DrawGlow(void* bits, int w, int h) {
    const int GW = 26; // 光晕宽度（像素）
    BYTE* p = (BYTE*)bits;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++, p += 4) {
            int d = x;
            if (y < d) d = y;
            if (w - 1 - x < d) d = w - 1 - x;
            if (h - 1 - y < d) d = h - 1 - y;
            if (d >= GW) continue;
            float t = 1.0f - (float)d / GW;
            int a = (int)(115 * t * t);
            if (d < 2) a = 160; // 最外缘亮线
            p[0] = 110; p[1] = 230; p[2] = 70; p[3] = (BYTE)a; // 绿 (R=70,G=230,B=110)
        }
    }
    // 预乘 alpha
    p = (BYTE*)bits;
    for (int i = 0; i < w * h; i++, p += 4) {
        p[0] = (BYTE)(p[0] * p[3] / 255);
        p[1] = (BYTE)(p[1] * p[3] / 255);
        p[2] = (BYTE)(p[2] * p[3] / 255);
    }
}

// 绿色光晕层资源（保留引用供淡出时重 ULW 递减全局 alpha）
static HWND g_glowWnd = NULL;
static HDC g_glowDc = NULL;
static HBITMAP g_glowDib = NULL;
static void* g_glowBits = NULL;
static int g_glowW = 0, g_glowH = 0, g_glowX = 0, g_glowY = 0;
static bool g_fadeOut = false;
static DWORD g_fadeT0 = 0;
static HANDLE g_fadeDoneEvt = NULL;
#define FADE_MS 450

// 顶部横幅："Agent 正在使用 Perlucid 控制您的电脑"（启动显示，数秒后淡出）
static HWND g_banWnd = NULL;
static HDC g_banDc = NULL;
static HBITMAP g_banDib = NULL;
static void* g_banBits = NULL;
static int g_banW = 0, g_banH = 0, g_banX = 0, g_banY = 0;
static bool g_banDone = false;
static DWORD g_banT0 = 0;
#define BAN_HOLD 5000
#define BAN_FADE 600

// 待机隐藏模式（--bg 自启动）：overlay 窗口只创建不显示，
// 收到第一条真实命令时唤醒显示（绿光+光标+横幅）——对齐远控"待机无绿光"设计
static volatile LONG g_idleHidden = 0;
static volatile LONG g_awake = 0;
static volatile LONG g_wake = 0;

static DWORD WINAPI OverlayThread(LPVOID) {
    GdipEnsureStarted();
    // 窗口在本线程创建（动画线程独占窗口）
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"PerlucidOverlayCursorV3";
    wc.hInstance = GetModuleHandleW(NULL);
    RegisterClassW(&wc);
    g_ov = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP,
        -3000, -3000, OV_W, OV_H, NULL, NULL, wc.hInstance, NULL);
    if (!g_ov) { EgLog("overlay: window create failed"); return 1; }

    HDC memDc = CreateCompatibleDC(NULL);
    void* bits = NULL;
    {
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = OV_W; bi.bV5Height = -OV_H;
        bi.bV5Planes = 1; bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
        HBITMAP dib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (!dib || !bits) { EgLog("overlay: DIB create failed"); return 1; }
        SelectObject(memDc, dib);
    }

    // ---- 绿色光晕层：引擎进程运行期间常驻，表示 GUI 正被 agent 使用 ----
    {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        HWND glow = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName, L"", WS_POPUP,
            vx, vy, vw, vh, NULL, NULL, wc.hInstance, NULL);
        if (glow) {
            HDC gdc = CreateCompatibleDC(NULL);
            void* gb = NULL;
            BITMAPV5HEADER bi{};
            bi.bV5Size = sizeof(bi);
            bi.bV5Width = vw; bi.bV5Height = -vh;
            bi.bV5Planes = 1; bi.bV5BitCount = 32;
            bi.bV5Compression = BI_BITFIELDS;
            bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
            bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
            HBITMAP gdib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &gb, NULL, 0);
            if (gdib && gb) {
                SelectObject(gdc, gdib);
                DrawGlow(gb, vw, vh);
                POINT dst = { vx, vy }, src = { 0, 0 };
                SIZE sz = { vw, vh };
                HDC sdc = GetDC(NULL);
                BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                if (!UpdateLayeredWindow(glow, sdc, &dst, &sz, gdc, &src, 0, &bf, ULW_ALPHA))
                    EgLog("overlay: glow ULW failed");
                ReleaseDC(NULL, sdc);
                // 保留资源供淡出（不删）
                g_glowWnd = glow; g_glowDc = gdc; g_glowDib = gdib; g_glowBits = gb;
                g_glowW = vw; g_glowH = vh; g_glowX = vx; g_glowY = vy;
                if (g_idleHidden)
                    EgLog("overlay: green glow ready (idle hidden)");
                else {
                    ShowWindow(glow, SW_SHOWNOACTIVATE);
                    EgLog("overlay: green glow shown");
                }
            }
            DeleteDC(gdc);
        }
        else EgLog("overlay: glow window create failed");
    }

    // ---- 虚拟光标常驻待机：停在主屏中央，引擎进程运行期间始终可见 ----
    {
        float cx = GetSystemMetrics(SM_CXSCREEN) / 2.0f;
        float cy = GetSystemMetrics(SM_CYSCREEN) / 2.0f;
        s_job = new AnimJob();
        s_job->sx = s_job->tx = (long)cx;
        s_job->sy = s_job->ty = (long)cy;
        s_curX = cx; s_curY = cy; s_startX = cx; s_startY = cy;
        s_white = false; s_firstShow = true; s_visible = true; s_phase = P_NONE;
        RenderFrame(memDc, bits, (long)cx - OV_W / 2, (long)cy - OV_H / 2, -1, 0);
        Present(memDc, bits, (long)cx - OV_W / 2, (long)cy - OV_H / 2, 1.0f);
        if (g_idleHidden)
            EgLog("overlay: persistent cursor ready (idle hidden)");
        else {
            ShowWindow(g_ov, SW_SHOWNOACTIVATE);
            EgLog("overlay: persistent cursor shown at screen center");
        }
    }

    // ---- 顶部横幅：启动提示（显示 BAN_HOLD 后淡出） ----
    {
        g_banW = 880; g_banH = 64; // 150% DPI 下 15pt≈30px/字，21 字需 ~730px，留余量
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = g_banW; bi.bV5Height = -g_banH;
        bi.bV5Planes = 1; bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
        g_banDib = (HBITMAP)CreateDIBSection(NULL, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &g_banBits, NULL, 0);
        if (g_banDib && g_banBits) {
            g_banDc = CreateCompatibleDC(NULL);
            SelectObject(g_banDc, g_banDib);
            memset(g_banBits, 0, (size_t)g_banW * g_banH * 4);
            {
                Gdiplus::Graphics g(g_banDc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
                Gdiplus::GraphicsPath pth;
                Gdiplus::REAL r = 16, W = (Gdiplus::REAL)g_banW, H = (Gdiplus::REAL)g_banH;
                pth.AddArc((Gdiplus::REAL)0, (Gdiplus::REAL)0, r * 2, r * 2, (Gdiplus::REAL)180, (Gdiplus::REAL)90);
                pth.AddArc(W - r * 2, (Gdiplus::REAL)0, r * 2, r * 2, (Gdiplus::REAL)270, (Gdiplus::REAL)90);
                pth.AddArc(W - r * 2, H - r * 2, r * 2, r * 2, (Gdiplus::REAL)0, (Gdiplus::REAL)90);
                pth.AddArc((Gdiplus::REAL)0, H - r * 2, r * 2, r * 2, (Gdiplus::REAL)90, (Gdiplus::REAL)90);
                pth.CloseFigure();
                Gdiplus::SolidBrush bg(Gdiplus::Color(235, 13, 15, 20));
                g.FillPath(&bg, &pth);
                Gdiplus::SolidBrush dot(Gdiplus::Color(255, 70, 230, 120));
                g.FillEllipse(&dot, 22.0f, 24.0f, 16.0f, 16.0f);
                Gdiplus::Font f(L"Microsoft YaHei UI", 15.0f, Gdiplus::FontStyleBold);
                Gdiplus::SolidBrush tb(Gdiplus::Color(240, 230, 238, 246));
                const wchar_t* bannerText = L"Agent is using Perlucid to control your computer";
                g.DrawString(bannerText, (INT)wcslen(bannerText), &f,
                             Gdiplus::PointF(50.0f, 17.0f), &tb);
            }
            BYTE* p = (BYTE*)g_banBits;
            for (int i = 0; i < g_banW * g_banH; i++, p += 4) {
                p[0] = (BYTE)(p[0] * p[3] / 255);
                p[1] = (BYTE)(p[1] * p[3] / 255);
                p[2] = (BYTE)(p[2] * p[3] / 255);
            }
            g_banX = (GetSystemMetrics(SM_CXSCREEN) - g_banW) / 2;
            g_banY = 18;
            g_banWnd = CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                wc.lpszClassName, L"", WS_POPUP, g_banX, g_banY, g_banW, g_banH, NULL, NULL, wc.hInstance, NULL);
            if (g_banWnd) {
                POINT dst = { g_banX, g_banY }, src = { 0, 0 };
                SIZE sz = { g_banW, g_banH };
                HDC sdc = GetDC(NULL);
                BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                UpdateLayeredWindow(g_banWnd, sdc, &dst, &sz, g_banDc, &src, 0, &bf, ULW_ALPHA);
                ReleaseDC(NULL, sdc);
                if (g_idleHidden) {
                    g_banDone = true; // 待机隐藏：横幅延迟到唤醒时再显示
                    EgLog("overlay: banner ready (idle hidden)");
                }
                else {
                    ShowWindow(g_banWnd, SW_SHOWNOACTIVATE);
                    g_banT0 = GetTickCount();
                    EgLog("overlay: banner shown");
                }
            }
        }
    }

    DWORD lastTick = GetTickCount();
    for (;;) {
        if (InterlockedExchangeAdd(&g_exit, 0)) break;

        // ---- 消息泵：可见的 overlay 窗口必须响应系统同步广播（WM_SETTINGCHANGE 等）。
        //      本线程没有泵时窗口 5s 后被判"未响应"，AppHangB1 直接关掉进程
        //      （实测：每次唤醒后 10-30s 引擎被系统关闭）----
        {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        // ---- 待机唤醒：第一条真实命令到达，整体显示（绿光+横幅+光标） ----
        if (g_wake) {
            g_wake = 0;
            if (!g_awake) {
                g_awake = 1;
                if (g_glowWnd) ShowWindow(g_glowWnd, SW_SHOWNOACTIVATE);
                if (g_banWnd && g_banDc) {
                    ShowWindow(g_banWnd, SW_SHOWNOACTIVATE);
                    g_banT0 = GetTickCount();
                    g_banDone = false;
                }
                ShowWindow(g_ov, SW_SHOWNOACTIVATE);
                EgLog("overlay: wake on first command");
            }
        }

        // ---- stop 优雅退出：绿光 + 横幅 + 虚拟光标整体渐隐 ----
        if (g_fadeOut) {
            DWORD e = GetTickCount() - g_fadeT0;
            float global = (e >= FADE_MS) ? 0.0f : 1.0f - (float)e / FADE_MS;
            BYTE a = (BYTE)(global * 255);
            if (g_glowWnd && g_glowDc) {
                POINT dst = { g_glowX, g_glowY }, src = { 0, 0 };
                SIZE sz = { g_glowW, g_glowH };
                HDC sdc = GetDC(NULL);
                BLENDFUNCTION bf{ AC_SRC_OVER, 0, a, AC_SRC_ALPHA };
                UpdateLayeredWindow(g_glowWnd, sdc, NULL, &sz, g_glowDc, &src, 0, &bf, ULW_ALPHA);
                ReleaseDC(NULL, sdc);
            }
            if (g_banWnd && g_banDc) {
                POINT dst = { g_banX, g_banY }, src = { 0, 0 };
                SIZE sz = { g_banW, g_banH };
                HDC sdc = GetDC(NULL);
                BLENDFUNCTION bf{ AC_SRC_OVER, 0, a, AC_SRC_ALPHA };
                UpdateLayeredWindow(g_banWnd, sdc, NULL, &sz, g_banDc, &src, 0, &bf, ULW_ALPHA);
                ReleaseDC(NULL, sdc);
            }
            if (s_job) {
                long ox = s_job->sx - OV_W / 2, oy = s_job->sy - OV_H / 2;
                RenderFrame(memDc, bits, ox, oy, -1, 0);
                Present(memDc, bits, ox, oy, global);
            }
            if (e >= FADE_MS) {
                if (g_glowWnd) ShowWindow(g_glowWnd, SW_HIDE);
                if (g_banWnd) ShowWindow(g_banWnd, SW_HIDE);
                ShowWindow(g_ov, SW_HIDE);
                EgLog("overlay: fade-out complete");
                SetEvent(g_fadeDoneEvt);
                break;
            }
            Sleep(33);
            continue;
        }

        // ---- 横幅生命周期：保持 BAN_HOLD 后淡出 ----
        if (g_banWnd && !g_banDone) {
            DWORD be = GetTickCount() - g_banT0;
            if (be > BAN_HOLD) {
                float bg = 1.0f - (float)(be - BAN_HOLD) / BAN_FADE;
                if (bg < 0) bg = 0;
                BYTE a = (BYTE)(bg * 255);
                POINT dst = { g_banX, g_banY }, src = { 0, 0 };
                SIZE sz = { g_banW, g_banH };
                HDC sdc = GetDC(NULL);
                BLENDFUNCTION bf{ AC_SRC_OVER, 0, a, AC_SRC_ALPHA };
                UpdateLayeredWindow(g_banWnd, sdc, NULL, &sz, g_banDc, &src, 0, &bf, ULW_ALPHA);
                ReleaseDC(NULL, sdc);
                if (bg <= 0) { ShowWindow(g_banWnd, SW_HIDE); g_banDone = true; }
            }
        }

        DWORD wait = WaitForSingleObject(g_evt, 33);
        // 取新任务
        if (wait == WAIT_OBJECT_0) {
            EnterCriticalSection(&g_cs);
            AnimJob* job = g_pending; g_pending = NULL;
            LeaveCriticalSection(&g_cs);
            if (job) {
                delete s_job;
                s_job = job;
                if (s_visible) {
                    s_startX = s_curX; s_startY = s_curY; s_firstShow = false;
                }
                else {
                    s_startX = (float)(job->sx + 80);
                    s_startY = (float)(job->sy - 120);
                    s_firstShow = true;
                }
                s_white = job->drag;
                s_phase = P_MOVE;
                s_pt0 = GetTickCount();
                s_visible = true;
                ShowWindow(g_ov, SW_SHOWNOACTIVATE);
                {
                    char b[160];
                    snprintf(b, 160, "overlay: job drag=%d sx=%ld sy=%ld visible=%d",
                             job->drag ? 1 : 0, job->sx, job->sy, s_visible ? 1 : 0);
                    EgLog(b);
                }
                Tick(memDc, bits);
            }
            lastTick = GetTickCount();
        }
        else if (wait == WAIT_TIMEOUT) {
            // 空闲推进动画
            if (s_phase != P_NONE && s_job) {
                Tick(memDc, bits);
            }
            lastTick = GetTickCount();
        }
    }
    return 0;
}

void OverlayStart() {
    if (g_thread) return;
    if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = true; }
    g_evt = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_thread = CreateThread(NULL, 0, OverlayThread, NULL, 0, NULL);
}

// 优雅退出淡出：设置标志后同步等待动画线程完成渐隐（~450ms），随后进程退出
void OverlayFadeOut() {
    if (!g_thread) return;
    if (!g_fadeDoneEvt) g_fadeDoneEvt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_fadeOut) { WaitForSingleObject(g_fadeDoneEvt, 800); return; }
    g_fadeT0 = GetTickCount();
    g_fadeOut = true;
    EgLog("overlay: fade-out flag set, waiting");
    DWORD w = WaitForSingleObject(g_fadeDoneEvt, 800);
    EgLog("overlay: fade wait result=%lu", w);
}

// 待机隐藏开关（须在 OverlayStart 前调用）
void OverlaySetIdleHidden() { g_idleHidden = 1; }

// 唤醒：第一条真实命令到达时由管道线程调用，overlay 线程统一显示全部窗口
void OverlayWake() {
    if (!g_idleHidden || g_awake || !g_thread) return;
    g_wake = 1;
    SetEvent(g_evt);
}

static void PostJob(AnimJob* job) {
    {
        char b[128];
        snprintf(b, 128, "overlay: postjob thread=%p evt=%p", (void*)g_thread, (void*)g_evt);
        EgLog(b);
    }
    if (!g_thread || !g_evt) {
        char b[96]; snprintf(b, 96, "overlay: job dropped thread=%p", (void*)g_thread); EgLog(b);
        delete job; return;
    }
    EnterCriticalSection(&g_cs);
    AnimJob* old = g_pending;
    g_pending = job;
    LeaveCriticalSection(&g_cs);
    delete old;
    BOOL se = SetEvent(g_evt);
    if (!se) EgLog("overlay: SetEvent failed");
}

void OverlayNotifyClick(long x, long y, const wchar_t* name) {
    AnimJob* j = new AnimJob();
    j->sx = x; j->sy = y; j->tx = x; j->ty = y;
    j->drag = false;
    if (name) j->name = name;
    PostJob(j);
}

void OverlayNotifyDrag(long sx, long sy, long tx, long ty, const wchar_t* name) {
    AnimJob* j = new AnimJob();
    j->sx = sx; j->sy = sy; j->tx = tx; j->ty = ty;
    j->drag = true;
    if (name) j->name = name;
    PostJob(j);
}
