// Perlucid-core.dll UIA 引擎接口
#pragma once
#include <string>
#include <vector>

struct EgRect { long left, top, right, bottom; };

// 初始化引擎（COM + UIA），成功返回 true
bool EgEngineInit();
void EgEngineShutdown();

// UTF-8 路径（"~" 或 "~/窗口/子元素"）解析为元素
// 失败时返回 nullptr，err 返回错误描述（UTF-8）
void* EgResolvePathUtf8(const std::string& pathUtf8, std::string& err);

// ---- 各命令实现，返回响应文本（UTF-8），ok 表示成功与否 ----
bool EgCmdWindows(const std::string& path, bool json, std::string& out);
bool EgCmdChildren(const std::string& path, const std::string& name, bool json, std::string& out);
bool EgCmdActivate(const std::string& path, const std::string& name, std::string& out);
bool EgCmdFront(const std::string& path, const std::string& name, std::string& out);
bool EgCmdSnap(const std::string& path, const std::string& name, std::string& out);
bool EgCmdClick(const std::string& path, const std::string& name, const std::string& btn, bool mouse, std::string& out);
bool EgCmdDrag(const std::string& path, const std::string& name, long tx, long ty, bool mouse, std::string& out);
bool EgCmdDragAt(long x1, long y1, long x2, long y2, std::string& out);
bool EgCmdGetText(const std::string& path, const std::string& name, long pa, long pb, std::string& out);
bool EgCmdImages(const std::string& path, std::string& out);
bool EgCmdGetImage(const std::string& path, const std::string& name, std::string& out);
bool EgCmdSend(const std::string& path, const std::string& seq, std::string& out);
bool EgCmdSendPost(const std::string& path, const std::string& seq, std::string& out);
bool EgCmdSetValue(const std::string& path, const std::string& name, const std::string& value, std::string& out);
bool EgCmdClickAt(long x, long y, const std::string& btn, std::string& out);
bool EgCmdMouseMove(long x, long y, std::string& out);
bool EgCmdTree(const std::string& path, const std::string& name, bool json, std::string& out);
bool EgCmdWaitFor(const std::string& path, const std::string& name, long timeoutMs, std::string& out);
bool EgCmdFind(const std::string& name, std::string& out);
bool EgCmdWinMove(const std::string& name, long x, long y, std::string& out);
bool EgCmdWinResize(const std::string& name, long w, long h, std::string& out);
bool EgCmdWinMin(const std::string& name, std::string& out);
bool EgCmdWinRestore(const std::string& name, std::string& out);
bool EgCmdScroll(const std::string& path, const std::string& name, const std::string& dir, long count, bool mouse, std::string& out);
bool EgCmdJs(const std::string& path, const std::string& code, std::string& out);

// ---- DLL 模组系统 ----
bool EgCmdModList(std::string& out);
bool EgCmdModExec(const std::string& modName, const std::string& payload, std::string& out);

// ---- CDP 调试协议（cdp_client.cpp）----
bool EgCmdCdp(const std::string& urlMatch, const std::string& code, std::string& out);
bool EgCmdCdpFile(const std::string& filePath, const std::string& urlMatch, std::string& out);

// ---- 工具 ----
std::string  EgWideToUtf8(const wchar_t* w, int len = -1);
std::wstring EgUtf8ToWide(const std::string& s);
void         EgLog(const char* fmt, ...);
