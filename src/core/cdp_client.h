// Perlucid-core.dll CDP（Chrome DevTools Protocol）客户端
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

// 受信点击（Input.dispatchMouseEvent，isTrusted=true）：spec = CSS 选择器（自动滚入视口）或 "x,y" 视口坐标
bool EgCmdCdpClick(const std::string& spec, const std::string& urlMatch, std::string& out);

// 受信拖动：from/to 各为选择器或 "x,y"，按下 + 插值移动 + 抬起
bool EgCmdCdpDrag(const std::string& from, const std::string& to, const std::string& urlMatch, std::string& out);

// 受信文本输入：可选先点进 selector 聚焦，然后 Input.insertText（IME 级插入，中文安全）
bool EgCmdCdpType(const std::string& text, const std::string& selector, const std::string& urlMatch, std::string& out);

// 元素查找：querySelectorAll dump（tag|文本片段|left,top,w,h），上限 20 条
bool EgCmdCdpFind(const std::string& selector, const std::string& urlMatch, std::string& out);

// 文本读取：选择器元素 innerText；空选择器读 body（截断 4000 字符）
bool EgCmdCdpText(const std::string& selector, const std::string& urlMatch, std::string& out);

// 列出全部标签页：[i] url | title
bool EgCmdCdpTabs(std::string& out);

// 激活标签页到前台（Target.activateTarget）
bool EgCmdCdpActivate(const std::string& urlMatch, std::string& out);
