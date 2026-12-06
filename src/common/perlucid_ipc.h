// Perlucid-cli 公共 IPC 协议
// CLI --(命名管道)--> Engine(core.dll)
#pragma once
#include <windows.h>
#include <cstdint>

#define EG_PIPE_NAME L"\\\\.\\pipe\\Perlucid"
#define EG_REQ_MAGIC 0x31474545UL  // 'EGU1'
#define EG_RSP_MAGIC 0x31544545UL

// 命令码（ASCII）
#define EG_CMD_PING     "ping"
#define EG_CMD_WINDOWS  "windows"    // list windows
#define EG_CMD_CHILDREN "children"   // list element
#define EG_CMD_ACTIVATE "activate"   // activate "name"
#define EG_CMD_FRONT    "front"      // BringToFront "name"
#define EG_CMD_SNAP     "snap"       // snapshot [name]
#define EG_CMD_CLICK    "click"      // click left|right [name]
#define EG_CMD_DRAG     "drag"       // drag "name" to (x,y)
#define EG_CMD_GETTEXT  "gettext"    // gettext at "name" from a% to b%
#define EG_CMD_IMAGES   "images"     // list image
#define EG_CMD_GETIMG   "getimg"     // getimage "name"
#define EG_CMD_SEND     "send"       // send "text" wait(sec) "text2"
#define EG_CMD_SETVAL   "setval"     // setvalue "元素名" "内容" (UIA ValuePattern)
#define EG_CMD_CLICKAT  "clickat"    // click at (x,y) 物理点击坐标
#define EG_CMD_TREE     "tree"       // tree —— 从当前路径输出整棵缩进树
#define EG_CMD_SCROLL   "scroll"     // scroll (up/down) [行数]，可带元素定位
#define EG_CMD_JS       "js"         // js "代码" —— 网页 JS 执行（地址栏 javascript: URL 直写）
#define EG_CMD_RESTART  "restart"    // restart —— 引擎自杀退出，看门狗拉起加载新 dll（热替换）
#define EG_CMD_MOVE     "move"       // mouse move to (x,y) —— 光标平滑悬停移动（不点击）
#define EG_CMD_SENDPOST "sendpost"   // sendpost "text" —— PostMessage WM_CHAR 直投键盘焦点 HWND（绕过 TSF，Chromium 编辑器可输入）
#define EG_CMD_DRAGAT   "dragat"     // dragat (x1,y1) to (x2,y2) —— 坐标版拖拽（真实光标，x/y=起点 a/b=终点）
#define EG_CMD_CDP      "cdp"        // cdp [url匹配] "代码" —— CDP 调试协议在页面执行 JS（extra 存代码）
#define EG_CMD_CDPF     "cdpf"       // cdpf "js文件" [url匹配] —— 从文件读 JS 经 CDP 执行（无长度限制）
#define EG_CMD_CDPSHOT  "cdpshot"    // cdpshot "保存路径" [url匹配] —— CDP Page.captureScreenshot 虚拟截图
#define EG_CMD_CDPCLICK "cdpclick"   // cdpclick "css选择器|x,y" [url匹配] —— Input 域受信点击（arg1=spec, arg2=url匹配）
#define EG_CMD_CDPDRAG  "cdpdrag"    // cdpdrag "起点" "终点" [url匹配] —— 受信拖动（arg1/arg2, extra=url匹配）
#define EG_CMD_CDPTYPE  "cdptype"    // cdptype "文本" ["选择器"] [url匹配] —— 受信输入（arg1=选择器, extra=文本）
#define EG_CMD_CDPFIND  "cdpfind"    // cdpfind "css选择器" [url匹配] —— querySelectorAll dump（arg1, arg2）
#define EG_CMD_CDPTEXT  "cdptext"    // cdptext ["css选择器"] [url匹配] —— innerText 读取（arg1, arg2）
#define EG_CMD_CDPTABS  "cdptabs"    // cdptabs —— 列出全部标签页（url|title）
#define EG_CMD_CDPACT   "cdpactivate" // cdpactivate "url匹配" —— 激活标签页到前台
#define EG_CMD_TELLUSER "telluser"   // telluser "markdown" —— agent 向用户展示消息窗口（extra 存 UTF-8 文本）
#define EG_CMD_STOP     "stop"       // stop —— 引擎优雅退出：绿光/横幅/光标渐隐后进程退出
#define EG_CMD_MODEXEC  "modexec"    // modexec "dll模组名" "宏\x1F参数1\x1F..." —— DLL 模组调用
#define EG_CMD_MODLIST  "modlist"    // modlist —— 列出已加载的 DLL 模组

// DLL 模组 API：引擎传给模组的底层原语集合（模组只收函数指针，无需链接 core.dll）
// 模组在引擎进程内运行，可任意调用 Win32 API；UIA/鼠标/键盘能力经由此表
struct EgModApi {
    int version;                         // 当前 = 1
    // 解析元素：path 如 "~/QQ"，name 为子串匹配名；返回 cookie（0=失败），用完 release
    int  (*resolve)(const char* pathUtf8, const char* nameUtf8);
    void (*release)(int cookie);
    // UIA 调用（InvokePattern，缺则 Legacy DoDefaultAction）；1 成功
    int  (*invoke)(int cookie);
    // UIA ValuePattern 直写文本；1 成功
    int  (*setValueW)(int cookie, const wchar_t* text);
    // 真实光标点击元素中心（先平滑移动）；1 成功
    int  (*focusClick)(int cookie);
    // 元素矩形（屏幕物理坐标）；1 成功
    int  (*rect)(int cookie, long* x, long* y, long* w, long* h);
    // 向当前键盘焦点输入文本（VK+扫描码路径，QQNT 可达；含 [键]/\n 解析）
    int  (*sendTextW)(const wchar_t* text);
    // 组合键："Ctrl+v" / "Enter" / "Ctrl+Shift+Esc"，+ 分隔；1 成功
    int  (*sendChordW)(const wchar_t* combo);
    // 真实光标点击屏幕坐标
    int  (*clickAt)(long x, long y);
    // 深搜当前路径树下所有"名称匹配 text"的可见元素，输出到 outUtf8：
    //   每行 "名称|x,y,w,h\n"，最多 30 条；返回命中条数
    int  (*treeFindText)(const char* pathUtf8, const wchar_t* text, char* outUtf8, int cap);
    // 写剪贴板（CF_UNICODETEXT）；1 成功
    int  (*clipSetW)(const wchar_t* text);
    // 引擎日志（logs\engine.log）
    void (*log)(const char* utf8);
    // v1.1：UIA 原生 FindFirst（名称属性条件，provider 内部搜索，比逐节点 DFS 快一个量级）
    int  (*findFast)(const char* pathUtf8, const char* nameUtf8);
};

// DLL 模组必须导出：
//   const wchar_t* EgModName();
//   int EgModExec(const wchar_t* macro, int argc, const wchar_t** argv,
//                 const EgModApi* api, char* outUtf8, int outCap);
// 返回 1 成功 / 0 失败；outUtf8 写回 UTF-8 结果文本（CLI 原样打印）
typedef const wchar_t* (*EgModNameFn)();
typedef int (*EgModExecFn)(const wchar_t* macro, int argc, const wchar_t** argv,
                           const EgModApi* api, char* outUtf8, int outCap);

#define EG_CMD_WAITFOR  "waitfor"    // waitfor "名" [秒] —— 轮询等待窗口/元素出现（a=超时毫秒）
#define EG_CMD_FIND     "find"       // find "名" —— 跨全部顶层窗口深搜元素，输出路径
#define EG_CMD_WINMOVE  "winmove"    // winmove "窗口名" (x,y) —— 移动窗口
#define EG_CMD_WINRESIZE "winresize" // winresize "窗口名" (w,h) —— 调整窗口大小（a=宽 b=高）
#define EG_CMD_WINMIN   "winmin"     // winmin "窗口名" —— 最小化
#define EG_CMD_WINRESTORE "winrestore" // winrestore "窗口名" —— 还原

#pragma pack(push, 1)
struct EgRequest {
    DWORD    magic;              // EG_REQ_MAGIC
    DWORD    mouse;              // 1 = 使用真实光标（mouse 前缀）
    char     cmd[24];            // 命令码
    char     path[1024];         // 当前路径，UTF-8，如 "~/记事本/确定"
    char     arg1[512];          // 参数1（元素/窗口名称，UTF-8）
    char     arg2[512];          // 参数2（left/right，UTF-8）
    char     extra[4096];        // send 键盘序列（编码后），UTF-8
    long     x;                  // drag 目标 x
    long     y;                  // drag 目标 y
    long     a;                  // gettext 起始百分比
    long     b;                  // gettext 结束百分比
    uint32_t json;               // 1 = 命令输出 JSON 结构（windows/children/tree 支持）
};
struct EgRespHdr {
    DWORD    magic;              // EG_RSP_MAGIC
    int32_t  ok;                 // 1 成功 / 0 失败
    uint32_t len;                // 后续 UTF-8 文本字节数
};
#pragma pack(pop)

#define EG_PATH_MAX 1024
