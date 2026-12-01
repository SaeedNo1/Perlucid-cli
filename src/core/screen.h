// GDI+ 截屏
#pragma once
#include <string>
// 进程级 GDI+ 生命周期（幂等，初始化一次永不关闭——避免 Shutdown 杀死 overlay 绘制）
void GdipEnsureStarted();
// 截取区域并保存为 PNG。
// hwnd 非空时优先用 PrintWindow 抓取窗口自身内容（即使被遮挡）；
// hwnd 为空或 PrintWindow 失败时回退 BitBlt 抓屏幕区域像素。
bool CaptureRectToPng(const struct EgRect& r, void* hwnd, std::wstring& file);
