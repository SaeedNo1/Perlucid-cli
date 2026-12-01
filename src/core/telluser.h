// agent → 用户 markdown 消息窗口
#pragma once
#include <string>
// 启动消息窗口线程（幂等，引擎初始化时调用）；窗口随引擎进程退出而消失
void TellUserStart();
// 渲染 markdown 消息并显示（线程安全；管道命令入口）
bool EgCmdTellUser(const char* utf8, std::string& out);
