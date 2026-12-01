# EasyGUI-cli

把 Windows GUI 变成 CLI —— 用命令行操控任意桌面应用，为 AI Agent 而生。

EasyGUI 基于 Windows UI Automation（UIA）引擎，把窗口和元素组织成可导航的路径树（`~` 是桌面根，`~/窗口名/子元素` 是路径，`activate` 类似 `cd`），让 agent 通过 cmd/PowerShell 就能发现、点击、输入、截屏、滚动、拖拽任何暴露 UIA 的应用（Win32 / Qt / WPF / Electron / UWP 等）。

## 特性

- **路径式导航**：`activate "记事本" → click "确定"`，像操作文件系统一样操作 GUI
- **无光标操控**：默认 UIA Invoke/消息点击，不打扰真人；`mouse` 前缀切换真实光标（先加速后减速平滑移动）
- **可视化反馈**：引擎运行期间屏幕四周绿光晕 + 常驻虚拟光标；点击/拖拽时飞向目标并显示标签，用户随时知道 agent 在做什么
- **telluser 消息窗**：`telluser "markdown"` 在屏幕右下角向用户展示消息（支持标题/列表/加粗/代码，可拖动/滚轮/调整大小）
- **网页操控**：`js`（地址栏注入）、`cdp`/`cdpf`（CDP 调试协议，无长度限制）、`sendpost`（PostMessage 直投，绕过 Chromium TSF）
- **会话锁**：同一时刻只允许一个会话操控，防止多个 agent 抢夺控制权；撞锁报错、空闲 180s 自动过期、`unlock` 强制解除
- **Agent 友好**：引擎首次启动返回系统提示词（用法/铁律/命令速查）；`--json` 结构化输出；`snapshot --b64` 即取即用
- **零 UAC**：用户态引擎（HKCU Run 登录自启），安装/卸载全程无管理员权限

## 安装

### 方式一：下载发行版

从 [Releases](https://gitee.com/SaeedNo1/easygui-cli/releases) 下载 zip，解压到任意目录，然后在目录下运行：

```
easygui install
```

即可把目录加入用户 PATH 并配置登录自启（无 UAC），新开终端后 `easygui` 全局可用。

### 方式二：源码构建

依赖 [MinGW-w64](https://winlibs.com/)（g++ ≥ 13）：

```
build.bat
```

产物在 `bin\`（easygui.exe / easygui_engine.exe / easygui_core.dll），同样运行 `easygui install`。

## 快速上手

```powershell
# 发现窗口
easygui 'list windows'

# 切换目标（类似 cd，支持标题短子串匹配）
easygui 'activate "记事本"'

# 发现元素（全树缩进输出 / 当前层级列表）
easygui 'tree'
easygui 'list element'

# 操作
easygui 'click "确定"'
easygui 'setvalue "地址和搜索栏" "https://gitee.com"'
easygui 'send "[Ctrl] s"'
easygui 'scroll down 5'

# 验证（截图以 base64 直接返回，agent 即取即用）
easygui 'snapshot --b64'

# 用完关闭引擎（绿光晕与虚拟光标消失）
easygui stop
```

## 命令速查

| 命令 | 说明 |
|------|------|
| `list windows` / `tree ["窗口"]` / `list element` | 发现窗口与元素（尾部加 `--json` 输出 JSON） |
| `waitfor "名" [秒]` | 轮询等待窗口/元素出现（默认 10s） |
| `find "名"` | 跨全部顶层窗口深搜元素，输出路径 |
| `activate "名"` / `activate ~` | 切换操作目标（类似 cd） |
| `bringtofront "窗口"` | 把窗口提到前台 |
| `click [left\|right] ["名"]` / `click at (x,y)` | 点击元素 / 物理坐标点击（UIA 盲区救急） |
| `drag "名" to (x,y)` / `dragat (x1,y1) to (x2,y2)` | 拖拽元素 / 坐标拖拽（起点在标题栏时自动改为移窗） |
| `winmove "窗口" (x,y)` / `winresize "窗口" (w,h)` | 移动 / 调整窗口大小 |
| `winmin "窗口"` / `winrestore "窗口"` | 最小化 / 还原窗口 |
| `setvalue "元素" "内容"` | 直写元素文本（UIA ValuePattern，无需焦点） |
| `send "序列" wait(秒)` | 键盘输入（`[Ctrl]` `[Enter]` `\n` 等） |
| `sendpost "文字"` | PostMessage 直投字符（Chromium 编辑器输入通道） |
| `clip "文本"` / `clip` | 写 / 读剪贴板（中文输入正解：clip + Ctrl+V） |
| `scroll (up\|down) [n]` | 滚轮 |
| `gettext ["名"] [from N%] [to M%]` | 读元素文本 |
| `snapshot ["窗口"]` / `snapshot --b64` | 截屏输出 PNG 路径 / base64 |
| `js "代码"` / `cdp [url匹配] "代码"` / `cdpf "文件"` | 网页执行 JS（地址栏 / CDP / CDP 文件注入） |
| `cdpshot "路径.png" [url匹配]` | CDP 虚拟截图 |
| `telluser "markdown"` | 在屏幕右下角消息窗向用户展示信息 |
| `mouse 前缀` | 任意交互命令前加 `mouse` 使用真实光标 |
| `stop` / `unlock` / `status` / `install` / `uninstall` | 管理命令 |

## 架构

```
easygui.exe (CLI + 交互 REPL)
      │  命名管道 \\.\pipe\EasyGUI
      ▼
easygui_engine.exe + easygui_core.dll (UIA 引擎，用户态常驻)
      │
      ├── uia_engine.cpp   UIA 树遍历 / 点击 / 拖拽 / 窗口管理
      ├── cdp_client.cpp   Chrome DevTools 协议（网页 JS / 虚拟截图）
      ├── overlay.cpp      绿光晕 + 虚拟光标 + 启动横幅
      ├── telluser.cpp     markdown 消息窗
      └── mouse/screen     真实鼠标 / 截屏
```

- 引擎以当前用户权限常驻（登录自启），互斥体防多实例，管道 ACL 仅限当前用户 SID
- 热替换：编译新 dll 后 `easygui restart`，守护进程自动拉起加载新 dll（零 UAC）
- 管道断开时 CLI 自动拉起引擎（约 2 秒就绪）

## 安全与边界

- 本工具会**真实操控屏幕上的 GUI**，绿光晕与虚拟光标始终提示当前状态；用完请 `easygui stop`
- 引擎以普通用户权限运行，不存在提权面；UAC 弹窗运行在安全桌面，无法自动化（请用户自己点）
- 管道 ACL 收窄到当前用户 SID；会话锁防止多 agent 并发抢夺

## License

[MIT](LICENSE)
