// 装饰性光标覆盖层：黑色金属质感，展示 agent 的无光标点击/拖动
// 随引擎进程常驻显示（进程运行即出现，进程退出即消失）；操作时淡入→平滑移动→点击特效→标签显示目标名；拖动时变白
// 屏幕四周绿色光晕层同步出现，表示 GUI 正被 agent 使用
#pragma once
// 启动覆盖层线程（幂等，引擎初始化时调用）
void OverlayStart();
// 点击特效（x,y 屏幕坐标 = 元素中心；name = 元素显示名）
void OverlayNotifyClick(long x, long y, const wchar_t* name);
// 拖动特效（起点→终点，白色光标 + 轨迹线）
void OverlayNotifyDrag(long sx, long sy, long tx, long ty, const wchar_t* name);
// 优雅退出：绿光/横幅/虚拟光标整体渐隐（同步 ~450ms），之后进程自行退出
void OverlayFadeOut();
// 待机隐藏（--bg 自启动）：overlay 只创建不显示，须在 OverlayStart 前调用
void OverlaySetIdleHidden();
// 唤醒：第一条真实命令到达时显示绿光/横幅/光标（幂等）
void OverlayWake();
