// 平滑鼠标实现：500ms 内先加速后减速（smoothstep），禁止瞬间跳转
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "mouse.h"

static void SendAbsMove(long x, long y) {
    // 多显示器虚拟桌面绝对坐标
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dx = (LONG)(((x - vx) * 65535) / (vw - 1));
    in.mi.dy = (LONG)(((y - vy) * 65535) / (vh - 1));
    SendInput(1, &in, sizeof(in));
}

void MouseSmoothMoveTo(long x, long y, int ms) {
    POINT cur;
    if (!GetCursorPos(&cur)) return;
    if (ms <= 0) { SendAbsMove(x, y); return; }
    int frames = ms / 15;
    if (frames < 5) frames = 5;
    for (int i = 1; i <= frames; i++) {
        double t = (double)i / frames;
        double e = t * t * (3.0 - 2.0 * t); // smoothstep：先加速后减速
        long px = cur.x + (long)((x - cur.x) * e);
        long py = cur.y + (long)((y - cur.y) * e);
        SendAbsMove(px, py);
        Sleep(ms / frames);
    }
}

static void SendBtn(DWORD flags) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    SendInput(1, &in, sizeof(in));
}

void MouseClick(bool rightBtn) {
    if (rightBtn) {
        SendBtn(MOUSEEVENTF_RIGHTDOWN); Sleep(40); SendBtn(MOUSEEVENTF_RIGHTUP);
    }
    else {
        SendBtn(MOUSEEVENTF_LEFTDOWN); Sleep(40); SendBtn(MOUSEEVENTF_LEFTUP);
    }
}
void MouseButtonDown() { SendBtn(MOUSEEVENTF_LEFTDOWN); }
void MouseButtonUp()   { SendBtn(MOUSEEVENTF_LEFTUP); }
