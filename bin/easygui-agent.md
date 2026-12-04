# EasyGUI Agent 使用须知

本提示在**工具启动后的第一条命令**返回一次（整个工作周期不重复；`easygui stop` 关闭工具后，下次启动会重新返回）。最后一条最重要。

## 铁律

1. **任务完成后立即运行 `easygui stop` 关闭引擎**——否则屏幕四周绿色光晕和虚拟光标会一直留在用户屏幕上。
2. **给用户留言只用 `telluser "markdown"`**（屏幕右下角圆角消息窗：支持 `# 标题`、`- 列表`、`**加粗**`、`` `代码` ``，`\n` 换行；可拖动/滚轮/调整大小）。不要用终端长输出打扰用户。
3. 中文/含 IME 文本输入：`clip "文本"` + `send "[Ctrl] v"`，或 `setvalue`（直写无需焦点）。网页编辑器（MathQuill/DevTools prompt）用 `sendpost "文本"`。
4. 每步操作后验证：`snapshot --b64`（看画面）或 `gettext` / `js`（读状态）。不要盲信返回 OK。
5. 窗口标题会变，操作前用短子串重新 `activate`；UAC 弹窗无法自动化，请用户自己点。
6. **会话锁**：同一时刻只允许一个会话操控 GUI（防多 agent 抢夺）。撞锁会收到"另一个 EasyGUI 会话正在运行"报错——等对方结束再试，或经用户同意后 `easygui unlock` 强制解除。锁空闲 180s 自动过期，不会死锁；`easygui stop` 会释放锁。

## 核心循环

```
waitfor "窗口短名" → activate → tree 或 list element（发现元素）
→ click / setvalue / send / scroll → snapshot --b64 验证
```

在 PowerShell 中整条命令用单引号包裹：`easygui 'click "确定"'`

## 命令速查

| 命令 | 说明 |
|------|------|
| `list windows` / `tree` / `list element` | 发现窗口与元素（尾部加 `--json` 输出 JSON 结构） |
| `waitfor "名" [秒]` | 轮询等待窗口/元素出现（默认 10s，启动应用后先 waitfor 再操作） |
| `find "名"` | 跨全部顶层窗口深搜元素，输出 "窗口/路径 \| 类型 \| rect"（多词空格分隔 AND 匹配） |
| `activate "名"` / `activate ~` | 切换目标（类似 cd） |
| `click "名"` / `click at "(x,y)"` | 点击（坐标必须加引号） |
| `setvalue "元素" "内容"` | 直写文本（首选） |
| `send "[Ctrl] a"` / `sendpost "文字"` | 组合键 / 网页编辑器字符输入 |
| `scroll up\|down [n]` / `drag "名" to (x,y)` | 滚轮 / 拖拽 |
| `dragat (x1,y1) to (x2,y2)` | 坐标拖拽；起点落在标题栏时自动改为直接移动窗口 |
| `winmove "窗口" (x,y)` / `winresize "窗口" (w,h)` | 移动 / 调整窗口大小（也支持 `x y` 两参数写法） |
| `winmin "窗口"` / `winrestore "窗口"` | 最小化 / 还原窗口 |
| `snapshot "名"` / `snapshot --b64` | 截屏（--b64 直接返回图片） |
| `gettext "元素"` / `clip`（无参数=读剪贴板） | 读文本 / 读剪贴板 |
| `cdp [url匹配] "js"` / `cdpf "文件"` / `cdpshot "路径.png"` | 浏览器 CDP：执行 JS / 大段 JS / 虚拟截图（浏览器需带 --remote-debugging-port 启动） |
| `cdpclick "选择器\|x,y"` / `cdpdrag "起点" "终点"` / `cdptype "文本" ["选择器"]` | CDP 受信输入（isTrusted=true，后台标签页可用；选择器自动滚入视口） |
| `cdpfind "选择器"` / `cdptext ["选择器"]` | CDP 元素查找（tag\|文本\|矩形）/ innerText 读取 |
| `cdptabs` / `cdpactivate "url匹配"` | 列出全部标签页（url\|title）/ 把标签页切到前台 |
| `telluser "markdown"` | 给用户留言（消息窗） |
| `loadmod "路径"` / `unloadmod "名"` / `list mods` | 安装 / 卸载 / 列出 .egm 模组 |
| `qq chat "会话名"` 等模组宏 | DLL 模组（引擎内运行，可写任意逻辑）；`qq sendmsg "名" "内容"` 发消息前会验证聊天标题 |

## 管理

- `easygui status`：引擎/自启状态（只探测不拉起）
- `easygui stop`：关闭引擎（绿光、虚拟光标、消息窗全部消失，同时释放会话锁）
- `easygui unlock`：强制解除会话锁（撞锁且确认对方会话已死时的逃生通道）
- `easygui install` / `uninstall`：登录自启配置（无 UAC）
- 引擎离线时任意命令会自动拉起引擎（约 2 秒就绪，无 UAC）

## 局域网远控（知情同意设计）

命令面与本地完全一致，只是执行点换到被控端引擎。被控端全程可见：认证成功即弹引擎绿光、常驻共享告示窗（状态 + AI 消息日志 + 红色"结束控制"按钮一键终止全部会话）、逐条命令分类审计。

```powershell
# 被控端
easygui set password "****"        # 纯 CLI：改密码先验证当前密码，再隐藏回显重输，不一致抛错（存 salt+hash，不存明文）
easygui remote serve --lan         # 启动守护进程 bin\remote\easygui_remote.exe（--shell 才允许 shell 类）
# 控制端
easygui remote list                # 发现内网主机（UDP beacon，6s）
easygui remote <ip> tree --password "****"          # 任意本地命令都可远控执行
easygui remote <ip> shell "dir" --password "****"   # 被控端 cmd（守护进程需 --shell 启动）
```

注意：远控命令不走本地会话锁；`shell` 默认关闭且首条命令会在被控屏幕弹告示（15s 自动关闭）；远控 `telluser` 不弹引擎消息窗，直接显示在共享告示窗的 AI 日志里；审计日志在被控端 `bin\remote\audit.log`。
