# perlucid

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

**Download a release** — grab the zip from [Releases](https://github.com/SaeedNo1/perlucid-cli/releases), extract anywhere, then:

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