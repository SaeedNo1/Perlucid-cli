// 平滑鼠标（真实光标）
#pragma once
// 500ms 内先加速后减速平滑移动到目标屏幕坐标（smoothstep）
void MouseSmoothMoveTo(long x, long y, int ms = 500);
// 在当前位置执行鼠标点击
void MouseClick(bool rightBtn);
void MouseButtonDown();
void MouseButtonUp();
