<p align="center"><img src="assets/logo.png" alt="Perlucid logo" width="220"></p>

# Perlucid

**Turn the Windows GUI into a filesystem — drive any desktop app from the command line. Built for AI agents.**

[![Platform](https://img.shields.io/badge/platform-win64-blueviolet)](#)
[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)
[![Language](https://img.shields.io/badge/C%2B%2B-17-informational)](#)
[![Dependencies](https://img.shields.io/badge/dependencies-none-success)](#)

`~` is the desktop. `~/window/element` is a path. `activate` is `cd`.

```powershell
perlucid 'activate "Notepad"'
perlucid 'click "OK"'
```

No screenshots. No pixel coordinates. No vision model in the loop.

---

## Why not just use a screenshot agent?

Most computer-use agents work like this: take a screenshot → send the image to a VLM → get back `(x, y)` → click → take another screenshot. Every step costs an image, and every click is a guess at pixels that shifts when a window moves or a font renders differently.

perlucid asks Windows directly, through **UI Automation**. The agent gets a compact text tree with names, control types and rectangles, and acts on **names** instead of coordinates:

```
[0] Window | Untitled - Notepad | (0,0)-(1280,720)
  [1] MenuBar | Application | (0,32)-(1280,52)
  [2] Edit | Text editor | (0,52)-(1280,680)
  [3] Button | Save | (1100,690)-(1180,714)
```

One call replaces a screenshot, and the target stays stable as long as the UI tree does.

| | screenshot + coordinates | perlucid |
|---|---|---|
| Per-step cost | one image | a few hundred bytes of text |
| Action target | pixel position | element name / control type |
| Survives window move, DPI change, theme change | no | yes |
| Works on Win32 / Qt / WPF / Electron / UWP | via pixels only | via each framework's own UIA tree |
| Needs a vision model | yes | no |

## Install

**Download a release** — grab the zip from [Releases](https://github.com/Astropsychology/Perlucid-cli/releases), extract anywhere, then:

```
perlucid install
```

This adds the directory to your user `PATH` and registers login autostart (**no UAC, no service, no admin**).

**Build from source** — requires [MinGW-w64](https://winlibs.com/) with `g++ ≥ 13`:

```
build.bat
```

Artifacts land in `bin\` (`perlucid.exe`, `perlucid_engine.exe`, `perlucid_core.dll`, `remote\perlucid_remote.exe`).

## Quick start

```powershell
perlucid 'list windows'                      # what's on screen
perlucid 'activate "Notepad"'                # cd into a window (title substring)
perlucid 'tree'                              # or: list element / find "Save"
perlucid 'setvalue "Text editor" "hello"'    # write text, no focus needed
perlucid 'click "Save"'                      # UIA patterns first, coordinates as fallback
perlucid 'snapshot --b64'                    # verify: PNG inlined as a data URL
perlucid stop                                # engine exits, glow and cursor disappear
```

Every command is one process, one line, exit code = success. Easy to shell out to from an agent loop.

## Commands

| Command | Description |
|---|---|
| `list windows` / `tree ["win"]` / `list element` | Discover windows and elements (append `--json` for structured output) |
| `find "name"` / `waitfor "name" [sec]` | Deep-search across all windows / poll until an element appears |
| `activate "name"` / `activate ~` | Switch target, like `cd` |
| `bringtofront` / `winmove` / `winresize` / `winmin` / `winrestore` | Window management |
| `click [left\|right] ["name"]` / `click at (x,y)` | Click by element, or by coordinate for UIA blind spots |
| `drag "name" to (x,y)` / `dragat (x1,y1) to (x2,y2)` | Drag element / coordinate drag |
| `setvalue "el" "text"` | Write text through UIA ValuePattern — no focus, no IME |
| `send "seq"` / `sendpost "text"` / `clip ["text"]` | Keystrokes, PostMessage input, clipboard |
| `gettext ["el"]` / `snapshot [--b64]` | Read text / screenshot |
| `scroll (up\|down) [n]` | Mouse wheel |
| `js "code"` / `cdp "code"` / `cdpf "file.js"` / `cdpshot` | Run JS in a browser page (omnibox, DevTools Protocol) |
| `telluser "markdown"` | Show an on-screen message to the human |
| `record [--seconds N] [--fps F]` | Record a window event stream (appear/vanish/move/resize/title/icon/focus) + synced screen frames to `bin\records\` |
| `mouse prefix` | Use the real cursor (smooth accelerate/decelerate) |
| `loadmod` / `unloadmod` / `list mods` | Install and call `.plmod` / DLL mods |
| `status` / `install` / `uninstall` / `unlock` / `stop` | Management |

### LAN remote control (opt-in, password-gated)

```
perlucid set password "****"          # pure CLI: verify old password, hidden retype
perlucid install                      # autostart switches to the remote daemon once a password exists
perlucid remote list                  # discover hosts on the LAN (UDP beacon)
perlucid remote 192.168.1.5 tree --password "****"
perlucid remote 192.168.1.5 shell "tasklist" --password "****"
```

The remote daemon runs on the controlled machine, requires a challenge-response password for
every action (observe / control / shell), logs everything to `audit.log`, shows a "being
controlled" banner plus an on-screen **End control** button while a session is active, and
asks for confirmation once before enabling shell sessions. The green glow only appears when
the engine is actually driven — idle standby is completely invisible.

Browser automation needs no mod — the built-in CDP command family (`cdp`, `cdpclick`,
`cdpfind`, `cdptabs`, ...) drives Chrome/Edge/Chromium directly.

## Writing mods

Two flavors, installed into `bin\mods\` and listed by `perlucid list mods`.

### Script mods (`.plmod`) — the easy way

A plain-text macro pack. First line must be the `#perlucid-mod` header, then directives
(`@name` required) and macro blocks; `#` lines are comments:

```
#perlucid-mod
@name mymod
@author you
@version 1.0
@desc Wrap a repetitive GUI sequence into one command

# one macro = one new command; $params expand automatically
@macro deploy $app
waitfor "Setup" 20
click "Next"
setvalue "path box" "$app"
send "[Enter]"

# macros can call other macros
@macro deployall
mymod deploy "C:\build\out.msi"
mymod deploy "C:\build\out.zip"
```

Validate, install and use — macros become plain commands (namespaced `mymod deploy ...`
or bare `deploy ...` if unambiguous):

```powershell
perlucid loadmod "mymod.plmod"     # syntax/conflict-checked, errors cite line numbers
perlucid list mods
perlucid mymod deploy "C:\build\out.msi"
perlucid unloadmod "mymod"
```

Rules: macro names must not clash with built-in commands (letters/digits/`_`/`-`, max 48
chars); a macro body must be non-empty; a macro can invoke built-ins and other macros.

### DLL mods — full logic

A DLL dropped into `bin\mods\` (top level or a subfolder per mod) is loaded by the engine
at startup. It must export two symbols:

```cpp
// perlucid_mod.cpp — build:
//   g++ -std=c++17 -O2 -municode -shared -o bin\mods\perlucid_mod.dll perlucid_mod.cpp -I src\common
#include "eg_ipc.h"   // src/common/eg_ipc.h — EgModApi + export signatures
#include <cstring>

static const wchar_t* EgModName() { return L"mymod"; }   // required export

extern "C" __declspec(dllexport) int EgModExec(
    const wchar_t* macro, int argc, const wchar_t** argv,
    const EgModApi* api, char* outUtf8, int outCap) {     // required export
    if (wcscmp(macro, L"greet") == 0) {
        // api->findFast / api->focusClick / api->setValueW / api->sendTextW /
        // api->sendChordW / api->clipSetW / api->treeFindText / api->log ...
        _snprintf(outUtf8, outCap, "hello %ls (%d args)", argc ? argv[0] : L"", argc);
        return 1;   // 1 = success
    }
    return 0;
}
```

`EgModApi` (version 1, see `src/common/eg_ipc.h`) exposes the engine's low-level
primitives: UIA element resolve/release, Invoke/ValuePattern, real-cursor click and
coordinate click, keyboard text and chord input, clipboard, deep element search and
engine logging — so a DLL mod can implement any app-specific logic that macros can't
express. Call it as `perlucid <modname> <macro> "args..."` (output goes to `outUtf8`).

### Share your mods

Built an adapter for an app others use? Please open an **issue** (or a PR) with the
`.plmod` file or DLL source attached — good mods will be linked in the README. Mods are
code: review anything before you load it, exactly like running a script from the internet.

## How it works

```
perlucid.exe (CLI + REPL)
      │  named pipe \\.\pipe\Perlucid  (DACL: current user SID only)
      ▼
perlucid_engine.exe + perlucid_core.dll   (your user, your session)
      ├── uia_engine.cpp   UIA tree walking, clicks, drags, window ops
      ├── cdp_client.cpp   Chrome DevTools Protocol (page JS, virtual screenshots)
      ├── overlay.cpp      green screen glow + virtual cursor
      ├── telluser.cpp     markdown message window
      └── mouse / screen   real cursor, screen capture
```

## Design notes

- **No elevation, ever.** The engine is an ordinary user-level process started from `HKCU\...\Run`. There is no service and no SYSTEM component, so there is no privilege boundary to cross: anything the tool can do, your own account could already do.
- **The pipe is scoped to you.** The named pipe DACL is built at runtime from the current user SID, and remote pipe clients are rejected.
- **One agent at a time.** A session lock (`bin\session.lock`, 180 s idle TTL, PID liveness check) makes concurrent agents fail loudly instead of fighting over the mouse.
- **Visible by design.** While the engine runs, a green screen glow and a persistent virtual cursor show what is being driven, and the cursor flies to each target. There is no silent mode — a tool that moves your mouse should be something you can see.
- **Mods are code.** `.plmod` and DLL mods can issue any command the CLI can. Treat a mod exactly like a script you are about to run.

## Status

Alpha, but used daily. Expect breaking changes between minor versions. Windows only — UIA is not portable, and Linux/macOS would need entirely different backends.

## License

[MIT](LICENSE)