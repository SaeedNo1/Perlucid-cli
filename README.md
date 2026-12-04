# EasyGUI-cli

Turn Windows GUI into a CLI — drive any desktop application from the command line. Built for AI agents.

EasyGUI is built on Windows UI Automation (UIA). It organizes windows and elements into a navigable path tree (`~` is the desktop root, `~/window/element` is a path, `activate` works like `cd`), so an agent can discover, click, type, screenshot, scroll and drag any app that exposes UIA — Win32 / Qt / WPF / Electron / UWP — entirely from cmd/PowerShell.

## Features

- **Path-based navigation**: `activate "Notepad" → click "OK"` — operate the GUI like a filesystem
- **Cursor-free control**: UIA Invoke / message-based clicks by default; add the `mouse` prefix for a real cursor with smooth accelerate/decelerate movement
- **Visual feedback**: green screen glow + persistent virtual cursor while the engine runs; it flies to targets on click/drag so users always see what the agent is doing
- **telluser message window**: `telluser "markdown"` shows rich messages in a bottom-right window (headings / lists / bold / code, draggable, scrollable, resizable)
- **Web automation**: `js` (omnibox injection), `cdp` / `cdpf` (Chrome DevTools Protocol, no length limit), `sendpost` (PostMessage bypassing Chromium TSF)
- **Session lock**: only one session may control the GUI at a time — prevents multiple agents from fighting over control; locks expire after 180s idle, `unlock` force-releases
- **Mod system**: `.egm` text mods adapt custom UIs (shipped: QQ, WeChat); `easygui loadmod "path"` validates and installs (detailed errors on failure), macros become callable commands with `$param` expansion and `modname macroname` namespacing
- **Agent-friendly**: engine prints a system prompt (usage / rules / command cheat sheet) on first launch; `--json` structured output; `snapshot --b64` screenshots ready to consume
- **Zero UAC**: user-mode engine (HKCU Run autostart); install/uninstall never requires admin

## Installation

### Option 1: Download a release

Grab the zip from [Releases](https://github.com/SaeedNo1/easygui-cli/releases), extract anywhere, then run:

```
easygui install
```

This adds the directory to your user PATH and configures login autostart (no UAC). `easygui` is available globally in new terminals.

### Option 2: Build from source

Requires [MinGW-w64](https://winlibs.com/) (g++ ≥ 13):

```
build.bat
```

Artifacts land in `bin\` (easygui.exe / easygui_engine.exe / easygui_core.dll); run `easygui install` afterwards.

## Quick Start

```powershell
# Discover windows
easygui 'list windows'

# Switch target (like cd; matches title substrings)
easygui 'activate "Notepad"'

# Discover elements
easygui 'tree'
easygui 'list element'

# Act
easygui 'click "OK"'
easygui 'setvalue "Address bar" "https://github.com"'
easygui 'send "[Ctrl] s"'
easygui 'scroll down 5'

# Verify (screenshot returned inline as base64)
easygui 'snapshot --b64'

# Done — shut the engine down (glow and virtual cursor disappear)
easygui stop
```

## Command Cheat Sheet

| Command | Description |
|---------|-------------|
| `list windows` / `tree ["win"]` / `list element` | Discover windows and elements (append `--json` for structured output) |
| `waitfor "name" [sec]` | Poll until a window/element appears (default 10s) |
| `find "name"` | Deep-search elements across all top-level windows, print paths |
| `activate "name"` / `activate ~` | Switch operation target (like cd) |
| `bringtofront "win"` | Bring window to front |
| `click [left\|right] ["name"]` / `click at (x,y)` | Click element / physical coordinate click (UIA blind spots) |
| `drag "name" to (x,y)` / `dragat (x1,y1) to (x2,y2)` | Drag element / coordinate drag (auto window-move when starting on a title bar) |
| `winmove "win" (x,y)` / `winresize "win" (w,h)` | Move / resize a window |
| `winmin "win"` / `winrestore "win"` | Minimize / restore a window |
| `setvalue "el" "text"` | Write element text directly (UIA ValuePattern, no focus needed) |
| `send "seq" wait(sec)` | Keyboard input (`[Ctrl]` `[Enter]` `\n` ...) |
| `sendpost "text"` | PostMessage character injection (Chromium editor input channel) |
| `clip "text"` / `clip` | Write / read clipboard (CJK input: clip + Ctrl+V) |
| `scroll (up\|down) [n]` | Mouse wheel |
| `gettext ["el"] [from N%] [to M%]` | Read element text |
| `snapshot ["win"]` / `snapshot --b64` | Screenshot to PNG path / inline base64 |
| `js "code"` / `cdp [urlMatch] "code"` / `cdpf "file"` | Execute JS in web pages (omnibox / CDP / CDP file injection) |
| `cdpshot "path.png" [urlMatch]` | CDP virtual screenshot |
| `telluser "markdown"` | Show a message to the user in an on-screen window |
| `loadmod "path"` / `unloadmod "name"` / `list mods` | Install / uninstall / list `.egm` mods |
| `qq sendmsg "Alice" "hi"` (mod macros) | Mod macros are callable as commands; disambiguate same-name macros via `modname macroname` |
| `mouse prefix` | Prepend `mouse` to any interactive command for a real cursor |
| `stop` / `unlock` / `status` / `install` / `uninstall` | Management commands |

## Architecture

```
easygui.exe (CLI + interactive REPL)
      │  named pipe \\.\pipe\EasyGUI
      ▼
easygui_engine.exe + easygui_core.dll (user-mode UIA engine)
      │
      ├── uia_engine.cpp   UIA tree walking / clicks / drags / window management
      ├── cdp_client.cpp   Chrome DevTools Protocol (page JS / virtual screenshots)
      ├── overlay.cpp      green glow + virtual cursor + startup banner
      ├── telluser.cpp     markdown message window
      └── mouse/screen     real mouse / screen capture
```

- The engine runs as the current user (login autostart), single instance via mutex, pipe ACL restricted to the current user SID
- Hot swap: build a new dll and run `easygui restart` — a watchdog relaunches the engine with the new dll (zero UAC)
- If the pipe is unreachable, the CLI auto-spawns the engine (~2s to ready)

## Safety & Boundaries

- This tool **really controls the GUI on your screen**; the green glow and virtual cursor always indicate its state — run `easygui stop` when done
- The engine runs unprivileged with no elevation surface; UAC prompts live on the secure desktop and cannot be automated (let the user click those)
- Pipe ACL is narrowed to the current user SID; the session lock prevents concurrent agents from interfering

## LAN Remote Control (informed-consent design)

Control another machine on the LAN through the same command surface. **Nothing is hidden from the controlled user**: the engine green glow appears the moment a session authenticates, the daemon keeps ONE persistent topmost window (status + AI message log + a red **结束控制 (End Control)** button that instantly kills all sessions), every command is classified (observe/control) and written to an audit log, and shell access is off by default with an on-screen warning.

```powershell
# On the machine being controlled:
easygui set password "****"    # pure CLI: hidden-echo retype confirm; changing requires the current password
easygui remote serve --lan     # daemon (bin\remote\easygui_remote.exe); add --shell to allow shell class
                               # default binds 127.0.0.1 only; --lan binds 0.0.0.0 and broadcasts a UDP beacon

# On the controller:
easygui remote list                                  # discover LAN hosts (UDP beacon, 6s)
easygui remote 192.168.1.5 tree --password "****"    # same commands as local, executed on the remote engine
easygui remote 192.168.1.5 shell "dir" --password "****"   # cmd on the remote side (daemon needs --shell)
```

Architecture — sensitive behavior is deliberately split so no single process accumulates a trojan-like profile:

```
controller CLI ──TCP 3779 (challenge-response auth, nonce anti-replay)──▶
  easygui_remote.exe (daemon, network face only: auth / classify / audit / forward)
      ── named pipe \\.\pipe\EasyGUI (protocol untouched) ──▶ easygui_engine.exe (execution face, green glow)
```

- Password stored as salt+SHA-256 hash in `bin\remote\auth.dat` (never plaintext); every connection re-reads it, so setting a password takes effect live; changing it requires the current password (verified CLI-side)
- Commands classified per call: `observe` (read-only: windows/tree/snap/…) vs `control` (click/send/setval/…) — unknown commands rejected; all logged to `bin\remote\audit.log`
- Engine is spawned by the daemon only after a successful auth (green glow = informed consent)
- Shell jobs run in a Job Object: the 结束控制 button (or a 120s timeout) kills the whole process tree
- UDP beacon on port 3778 every 5s (`--lan` only) for `remote list` discovery
- Remote `telluser` messages are intercepted by the daemon and shown in the shared window's AI message log (the only GUI besides the end-control button); shell notices auto-dismiss after 15s

## Mods

Two mod types — both loaded from the `mods\` directory next to the exe:

### DLL mods (full power)

A DLL mod runs **inside the engine** and receives the `EgModApi` function-pointer table: UIA element resolution (native `FindFirst`/`FindAll`, hang-proof path resolution), Invoke / ValuePattern, real-input clicks (instant), keyboard (VK-scancode path, reaches QQNT), clipboard, logging — plus unrestricted Win32 access. Export two symbols:

```cpp
#include "eg_ipc.h"   // src/common/eg_ipc.h — EgModApi + contract

extern "C" __declspec(dllexport) const wchar_t* EgModName() { return L"qq"; }
extern "C" __declspec(dllexport) int EgModExec(const wchar_t* macro, int argc, const wchar_t** argv,
                                               const EgModApi* api, char* outUtf8, int outCap) {
    // dispatch macro/argv freely — e.g. app-specific recipes, retries, verification
    return 0;
}
```

Build and load (`bin/mods/qq/qqmod.cpp` is a working QQNT adapter: open a chat via FindFirst + instant click + title verification, then paste-send with clipboard):

```
g++ -std=c++17 -O2 -municode -shared -o bin\mods\qq\qqmod.dll bin\mods\qq\qqmod.cpp -I src\common
easygui qq chat "contact"          :: dll mod: modname + macro
easygui qq sendmsg "contact" "hi"  :: verifies the chat title before typing anything
```

All mods live in one place: `bin\mods\` next to the exe, **one folder per mod** containing the source (dll mods), the mod file (`.egm`), and a README explaining usage — see `bin/mods/qq` and `bin/mods/weixin`. The engine auto-discovers both `mods\*.dll` / `mods\*.egm` and one folder level deep (`mods\<name>\*`); `easygui restart` hot-reloads DLL mods. DLL mods execute arbitrary code in the engine process — only install mods you trust.

### Script mods (.egm, lightweight)

`.egm` is a plain-text macro format — sequences of existing easygui commands with `$param` substitution. Good for packaging action recipes, not for creating new primitives (see `bin/mods/weixin`):

```
easygui loadmod "bin/mods/weixin/weixin.egm"  :: validates; detailed line-numbered errors on failure
easygui list mods                  :: egm mods + dll mods
easygui unloadmod "name"
```

### QQNT notes (qqmod)

QQNT (Electron, 9.9.x) rejects UIA Invoke/DoDefaultAction (UIA is read-only), its search suggestions are not clickable via automation, and only SendInput-level input drives it. `qq chat` opens a visible-list conversation in ~4s (FindFirst + instant click + header verification); `qq sendmsg` refuses to type until the chat title is verified. Contacts must be in the visible conversation list.

### Browser automation via CDP (Edge/Chrome)

Launch the browser with a debug port once (`msedge --remote-debugging-port=9222`), or let EasyGUI discover the port from Edge's `DevToolsActivePort` file. All commands are fully virtual — no focus stealing, no IME, no clipboard:

| command | what it does |
|---|---|
| `cdp [url匹配] "js"` | evaluate JS in the page (`Runtime.evaluate`) |
| `cdpf "js文件" [url匹配]` | evaluate a large JS file (no IPC length limit) |
| `cdpshot "路径.png" [url匹配]` | virtual screenshot via `Page.captureScreenshot` |
| `cdpclick "选择器\|x,y" [url匹配]` | **trusted** click (`Input.dispatchMouseEvent`); selector auto-scrolls into view |
| `cdpdrag "起点\|x,y" "终点\|x,y" [url匹配]` | trusted drag (press + 24 interpolated moves + release) |
| `cdptype "文本" ["选择器"] [url匹配]` | type text (clicks into the selector first, then `Input.insertText`; JS fallback for background tabs) |
| `cdpfind "选择器" [url匹配]` | list matched elements: `tag\|text\|left,top,w,h` (max 20) |
| `cdptext ["选择器"] [url匹配]` | read `innerText` (whole body if no selector) |
| `cdptabs` / `cdpactivate "url匹配"` | list all tabs (`url\|title`) / bring a tab to the front |

`url匹配` = substring to pick the tab; omit for the first page. `isTrusted=true` events from the `Input` domain are accepted by sites that ignore synthetic JS events. Note: HTML5 native drag-and-drop (`draggable=true` + drop zones) needs drag events, not mouse events — use `cdp` with `DragEvent` dispatch for those.

## License

[MIT](LICENSE)
