// record.h —— 桌面录制：窗口事件流 + 同步录屏帧（CLI 侧，纯监控不操控引擎）
#ifndef EG_RECORD_H
#define EG_RECORD_H
#include <vector>
#include <string>

// greenlit record [--seconds N] [--fps F] [--outdir DIR] | greenlit record stop
int CmdRecord(const std::vector<std::wstring>& args);

#endif
