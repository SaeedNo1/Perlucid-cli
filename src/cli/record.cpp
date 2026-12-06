// record.cpp —— greenlit record：桌面录制（窗口事件流 + 同步录屏帧）
// 设计：CLI 侧纯监控（不动引擎、不操控）。500ms 轮询 EnumWindows 跟踪每个
// 可见顶层窗口的出现/消失/移动/尺寸/标题/图标变化与前台切换，输出时间轴
// 事件流（stdout + events.log）；同时按 --fps 每秒抓全屏 PNG（GDI+），
// manifest.txt 记录帧↔时间戳对齐。视频里只有像素没有语义，事件流才是真相源。
#include "record.h"
#include <windows.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <cstdio>
#include <string>
#include <vector>
#include <map>
#include <algorithm>

// ---------------- 输出（UTF-8 行，stdout + events.log 双写）----------------
static FILE* g_logFile = NULL;

static void Utf8Out(const wchar_t* s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    std::string u(n, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, s, -1, &u[0], n, NULL, NULL);
    if (!u.empty() && u.back() == '\0') u.pop_back();
    u += "\r\n";
    fputs(u.c_str(), stdout);
    if (g_logFile) { fputs(u.c_str(), g_logFile); fflush(g_logFile); }
}

static std::wstring TitleOf(HWND h) {
    wchar_t buf[256] = L"";
    int n = GetWindowTextW(h, buf, 255);
    if (n <= 0) return L"(Untitled)";
    return buf;
}

// ---------------- 窗口跟踪 ----------------
struct WinInfo {
    std::wstring title;
    RECT rc{};
    ULONG_PTR icon = 0;   // GCLP_HICON 句柄值（变化=图标更换）
};

typedef std::map<HWND, WinInfo> WinMap;

static bool IsCloaked(HWND h) {
    int cloaked = 0;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
        return false;
    return cloaked != 0; // UWP 挂起/隐藏壳窗口剔除
}

static BOOL CALLBACK CollectProc(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h)) return TRUE;
    if (IsCloaked(h)) return TRUE;
    RECT rc{};
    if (!GetWindowRect(h, &rc)) return TRUE;
    wchar_t cls[64] = L"";
    GetClassNameW(h, cls, 63);
    // 剔除无意义壳窗口（零尺寸 + 无标题）
    if (rc.right - rc.left <= 0 || rc.bottom - rc.top <= 0) return TRUE;
    if (rc.left < -10000) return TRUE; // 虚拟桌面/挂起窗口（如 -25600 坐标的隐藏壳）剔除
    WinInfo wi;
    wi.title = TitleOf(h);
    wi.rc = rc;
    wi.icon = GetClassLongPtrW(h, GCLP_HICON);
    (*reinterpret_cast<WinMap*>(lp))[h] = wi;
    return TRUE;
}

// ---------------- 录屏帧（GDI+ PNG）----------------
static ULONG_PTR g_gdipToken = 0;
static CLSID g_pngClsid{};

static bool GdipInit() {
    Gdiplus::GdiplusStartupInput si{};
    if (Gdiplus::GdiplusStartup(&g_gdipToken, &si, NULL) != Gdiplus::Ok) return false;
    UINT num = 0, n = 0;
    Gdiplus::GetImageEncodersSize(&num, &n); // MinGW 签名：两个出参
    if (n == 0) return false;
    std::vector<BYTE> buf(n);
    Gdiplus::ImageCodecInfo* infos = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(num, n, infos);
    for (UINT i = 0; i < num; i++)
        if (wcscmp(infos[i].MimeType, L"image/png") == 0) { g_pngClsid = infos[i].Clsid; break; }
    return g_pngClsid.Data1 != 0;
}

// 全屏抓一帧存 PNG，返回文件名（相对秒内嵌进文件名便于人工对齐）
static bool GrabFrame(const std::wstring& dir, int seq, double tSec, std::wstring* outName) {
    HDC scr = GetDC(NULL);
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    HDC mem = CreateCompatibleDC(scr);
    HBITMAP bmp = CreateCompatibleBitmap(scr, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, scr, 0, 0, SRCCOPY | CAPTUREBLT); // CAPTUREBLT 含分层窗口
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);

    Gdiplus::Bitmap bitmap(bmp, NULL);
    wchar_t name[64];
    _snwprintf(name, 63, L"f%06u_+%09.3fs.png", (unsigned)seq, tSec);
    std::wstring path = dir + L"\\" + name;
    bool ok = bitmap.Save(path.c_str(), &g_pngClsid, NULL) == Gdiplus::Ok;    DeleteObject(bmp);
    if (ok) *outName = name;
    return ok;
}

// ---------------- 停止机制 ----------------
static HANDLE g_stopEvent = NULL; // Local\GreenlitRecordExit（record stop 用）
static volatile bool g_ctrlC = false;

static BOOL WINAPI CtrlCProc(DWORD) { g_ctrlC = true; Sleep(200); return TRUE; }

static bool ShouldStop() {
    if (g_ctrlC) return true;
    return WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0;
}

// ---------------- 主流程 ----------------
static std::wstring NowStamp() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[32];
    _snwprintf(b, 31, L"%04u%02u%02u_%02u%02u%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

int CmdRecord(const std::vector<std::wstring>& args) {
    // ---- 参数 ----
    double maxSec = 0;   // 0 = 直到 stop/Ctrl+C
    double fps = 2.0;    // 录屏帧率（帧/秒）
    std::wstring outDir;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == L"--seconds" && i + 1 < args.size()) maxSec = _wtof(args[++i].c_str());
        else if (args[i] == L"--fps" && i + 1 < args.size()) fps = _wtof(args[++i].c_str());
        else if (args[i] == L"--outdir" && i + 1 < args.size()) outDir = args[++i];
        else {
            Utf8Out(L"[ERROR] Unknown argument. Usage: greenlit record [--seconds N] [--fps F] [--outdir DIR]\r\n");
            return 1;
        }
    }
    if (fps <= 0 || fps > 10) fps = 2.0;

    // ---- 输出目录 ----
    wchar_t mod[MAX_PATH]; GetModuleFileNameW(NULL, mod, MAX_PATH);
    wchar_t* slash = wcsrchr(mod, L'\\'); if (slash) *slash = 0;
    if (outDir.empty()) outDir = std::wstring(mod) + L"\\records\\rec_" + NowStamp();
    // CreateDirectoryW 一次只能建一级，逐级创建（records → rec_xxx → frames）
    CreateDirectoryW((std::wstring(mod) + L"\\records").c_str(), NULL);
    CreateDirectoryW(outDir.c_str(), NULL);
    std::wstring framesDir = outDir + L"\\frames";
    CreateDirectoryW(framesDir.c_str(), NULL);

    // ---- stop 事件 + 单实例登记 ----
    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, L"Local\\GreenlitRecordExit");
    if (g_stopEvent && GetLastError() == ERROR_ALREADY_EXISTS) {
        Utf8Out(L"[ERROR] A recording is already in progress (run greenlit record stop to stop it)\r\n");
        return 1;
    }
    SetConsoleCtrlHandler(CtrlCProc, TRUE);

    // ---- 打开 events.log ----
    std::wstring logPath = outDir + L"\\events.log";
    // 普通窄模式打开，fputs 直写 UTF-8 字节（ccs=UTF-8 的宽流会被 fputs 破坏）
    _wfopen_s(&g_logFile, logPath.c_str(), L"w");
    if (!g_logFile) {
        Utf8Out(L"[ERROR] Failed to create events.log\r\n");
        return 1;
    }

    if (!GdipInit()) {
        Utf8Out(L"[ERROR] GDI+ initialization failed (cannot save recording frames)\r\n");
        return 1;
    }

    // ---- 基线快照 ----
    ULONGLONG t0 = GetTickCount64();
    auto elapsed = [&]() { return (GetTickCount64() - t0) / 1000.0; };
    WinMap prev;
    EnumWindows(CollectProc, reinterpret_cast<LPARAM>(&prev));
    HWND prevForeground = GetForegroundWindow();

    wchar_t line[512];
    _snwprintf(line, 511, L"[+0.000] Recording started  output=%s  fps=%.1f", outDir.c_str(), fps);
    Utf8Out(line);
    _snwprintf(line, 511, L"[+0.000] Baseline windows: %zu", prev.size());
    Utf8Out(line);
    for (auto& kv : prev) {
        _snwprintf(line, 511, L"[+0.000] exist  \"%s\" hwnd=%p rect=(%ld,%ld)-(%ld,%ld)",
                   kv.second.title.c_str(), kv.first,
                   kv.second.rc.left, kv.second.rc.top, kv.second.rc.right, kv.second.rc.bottom);
        Utf8Out(line);
    }

    // manifest：帧名 + 相对秒 + 分辨率
    std::wstring manifestPath = outDir + L"\\manifest.txt";
    FILE* mf = NULL;
    _wfopen_s(&mf, manifestPath.c_str(), L"w, ccs=UTF-8"); // manifest 用 fwprintf 宽写

    // ---- 主循环 ----
    double frameInterval = 1000.0 / fps;
    ULONGLONG nextFrame = t0;
    int frameSeq = 0;
    ULONGLONG lastPoll = t0;
    while (!ShouldStop()) {
        ULONGLONG now = GetTickCount64();
        double t = elapsed();

        // 到时抓帧
        if ((double)(now - nextFrame) >= frameInterval) {
            nextFrame = now;
            std::wstring fname;
            if (GrabFrame(framesDir, ++frameSeq, t, &fname) && mf) {
                fwprintf(mf, L"%ls\t%.3f\t%dx%d\n", fname.c_str(), t,
                         GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
                fflush(mf);
            }
        }

        // 500ms 轮询窗口差异
        if (now - lastPoll >= 500) {
            lastPoll = now;
            WinMap cur;
            EnumWindows(CollectProc, reinterpret_cast<LPARAM>(&cur));
            // 出现 / 变化
            for (auto& kv : cur) {
                HWND h = kv.first;
                const WinInfo& ci = kv.second;
                auto it = prev.find(h);
                if (it == prev.end()) {
                    _snwprintf(line, 511, L"[+%09.3f] appear  \"%s\" hwnd=%p rect=(%ld,%ld)-(%ld,%ld)",
                               t, ci.title.c_str(), h,
                               ci.rc.left, ci.rc.top, ci.rc.right, ci.rc.bottom);
                    Utf8Out(line);
                }
                else {
                    const WinInfo& pi = it->second;
                    if (pi.rc.left != ci.rc.left || pi.rc.top != ci.rc.top) {
                        _snwprintf(line, 511, L"[+%09.3f] move    \"%s\" (%ld,%ld)->(%ld,%ld)",
                                   t, ci.title.c_str(), pi.rc.left, pi.rc.top, ci.rc.left, ci.rc.top);
                        Utf8Out(line);
                    }
                    if (pi.rc.right - pi.rc.left != ci.rc.right - ci.rc.left ||
                        pi.rc.bottom - pi.rc.top != ci.rc.bottom - ci.rc.top) {
                        _snwprintf(line, 511, L"[+%09.3f] resize  \"%s\" %ldx%ld->%ldx%ld",
                                   t, ci.title.c_str(),
                                   pi.rc.right - pi.rc.left, pi.rc.bottom - pi.rc.top,
                                   ci.rc.right - ci.rc.left, ci.rc.bottom - ci.rc.top);
                        Utf8Out(line);
                    }
                    if (pi.title != ci.title) {
                        _snwprintf(line, 511, L"[+%09.3f] title   \"%s\"->\"%s\" hwnd=%p",
                                   t, pi.title.c_str(), ci.title.c_str(), h);
                        Utf8Out(line);
                    }
                    if (pi.icon != ci.icon) {
                        _snwprintf(line, 511, L"[+%09.3f] icon    \"%s\" hwnd=%p icon handle %p->%p",
                                   t, ci.title.c_str(), h, (void*)pi.icon, (void*)ci.icon);
                        Utf8Out(line);
                    }
                }
            }
            // 消失
            for (auto& kv : prev) {
                if (cur.find(kv.first) == cur.end()) {
                    _snwprintf(line, 511, L"[+%09.3f] vanish  \"%s\" hwnd=%p",
                               t, kv.second.title.c_str(), kv.first);
                    Utf8Out(line);
                }
            }
            // 前台切换
            HWND fg = GetForegroundWindow();
            if (fg != prevForeground) {
                auto it = cur.find(fg);
                _snwprintf(line, 511, L"[+%09.3f] focus   \"%s\" hwnd=%p",
                           t, it != cur.end() ? it->second.title.c_str() : L"(unknown)",
                           fg);
                Utf8Out(line);
                prevForeground = fg;
            }
            prev = std::move(cur);
        }

        // 到达限定时长
        if (maxSec > 0 && t >= maxSec) break;
        Sleep(30);
    }

    double total = elapsed();
    if (mf) { fclose(mf); }
    fclose(g_logFile);
    g_logFile = NULL;
    if (g_gdipToken) { Gdiplus::GdiplusShutdown(g_gdipToken); g_gdipToken = 0; }

    _snwprintf(line, 511, L"[+%09.3f] Recording finished  events=%s  frames=%d  dir=%s",
               total,
               L"events.log", frameSeq, outDir.c_str());
    Utf8Out(line);
    return 0;
}
