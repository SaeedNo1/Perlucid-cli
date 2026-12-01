// EasyGUI-core.dll CDP（Chrome DevTools Protocol）客户端
// 通过 --remote-debugging-port=9222 直连浏览器，在页面内执行任意 JS
// 完全虚拟操作：不依赖前台窗口 / 键盘焦点 / IME / 剪贴板 / CSP
#pragma once
#include <string>

// arg1 = 目标页 URL 匹配子串（空或"~"取第一个 page）
// code = 要执行的 JS（Runtime.evaluate）
bool EgCmdCdp(const std::string& urlMatch, const std::string& code, std::string& out);

// 从 UTF-8 文件读 JS 执行（绕过 IPC 4096 字节限制，可注入大段表达式）
bool EgCmdCdpFile(const std::string& filePath, const std::string& urlMatch, std::string& out);

// CDP Page.captureScreenshot 截图保存到文件（虚拟截图，无头模式可用）
// arg1 = 保存路径(png)，urlMatch 同上
bool EgCmdCdpShot(const std::string& savePath, const std::string& urlMatch, std::string& out);
