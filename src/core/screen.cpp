// GDI+ 截屏实现（BitBlt 屏幕 DC → PNG 保存）
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wtypes.h>
#ifndef PROPID
typedef ULONG PROPID;
#endif
#include <gdiplus.h>
#include "screen.h"
#include "uia_engine.h"

void GdipEnsureStarted() {
    static ULONG_PTR tok = 0;
    if (!tok) {
        Gdiplus::GdiplusStartupInput gsi;
        Gdiplus::GdiplusStartup(&tok, &gsi, NULL);
    }
}

bool CaptureRectToPng(const EgRect& r, void* hwndVoid, std::wstring& file) {
    HWND hwnd = (HWND)hwndVoid;
    GdipEnsureStarted(); // GDI+ 进程级单次初始化（Shutdown 会杀死 overlay 绘制，绝不能调）

    int w = (int)(r.right - r.left);
    int h = (int)(r.bottom - r.top);
    bool captured = false;
    HDC wdc = NULL, sdc = NULL;
    if (hwnd) wdc = GetWindowDC(hwnd);
    else sdc = GetDC(NULL);
    HDC base = wdc ? wdc : sdc;
    HDC mdc = CreateCompatibleDC(base);
    HBITMAP bmp = CreateCompatibleBitmap(base, w, h);
    HGDIOBJ old = SelectObject(mdc, bmp);
    if (hwnd) {
        // PW_RENDERFULLCONTENT (2)：包含 DirectComposition/硬件加速内容（Win8.1+）
        captured = PrintWindow(hwnd, mdc, 2) != 0;
    }
    if (!captured) {
        if (!sdc) sdc = GetDC(NULL);
        captured = BitBlt(mdc, 0, 0, w, h, sdc, r.left, r.top, SRCCOPY | CAPTUREBLT) != 0; // CAPTUREBLT: 含分层窗口（装饰光标）
    }
    SelectObject(mdc, old);
    DeleteDC(mdc);
    if (wdc) ReleaseDC(hwnd, wdc);
    if (sdc) ReleaseDC(NULL, sdc);
    if (!captured) { DeleteObject(bmp); return false; }

    bool ok = false;
    Gdiplus::GpBitmap* bm = NULL;
    if (Gdiplus::DllExports::GdipCreateBitmapFromHBITMAP(bmp, NULL, &bm) == Gdiplus::Ok && bm) {
        // 找 PNG 编码器 CLSID
        UINT n = 0, sz = 0;
        if (Gdiplus::DllExports::GdipGetImageEncodersSize(&n, &sz) == Gdiplus::Ok && sz > 0) {
            char* buf = new char[sz];
            Gdiplus::ImageCodecInfo* encs = (Gdiplus::ImageCodecInfo*)buf;
            if (Gdiplus::DllExports::GdipGetImageEncoders(n, sz, encs) == Gdiplus::Ok) {
                CLSID pngCls = {};
                for (UINT i = 0; i < n; i++) {
                    if (wcscmp(encs[i].MimeType, L"image/png") == 0) { pngCls = encs[i].Clsid; break; }
                }
                if (pngCls.Data1) {
                    // 保存到 exe 目录下 captures 目录
                    wchar_t mod[MAX_PATH]; GetModuleFileNameW(NULL, mod, MAX_PATH);
                    wchar_t* slash = wcsrchr(mod, L'\\'); if (slash) *slash = 0;
                    wchar_t dir[MAX_PATH]; _snwprintf(dir, MAX_PATH - 1, L"%s\\captures", mod);
                    CreateDirectoryW(dir, NULL);
                    SYSTEMTIME st; GetLocalTime(&st);
                    wchar_t path[MAX_PATH];
                    _snwprintf(path, MAX_PATH - 1, L"%s\\cap_%04u%02u%02u_%02u%02u%02u_%03u.png",
                               dir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
                    if (Gdiplus::DllExports::GdipSaveImageToFile(bm, path, &pngCls, NULL) == Gdiplus::Ok) { file = path; ok = true; }
                }
            }
            delete[] buf;
        }
        Gdiplus::DllExports::GdipDisposeImage(bm); // GDI+ 内部分配的对象必须用平坦 API 释放
    }
    DeleteObject(bmp);
    return ok;
}
