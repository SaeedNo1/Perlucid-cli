# Greenlit Agent Guide

This notice is returned once, on the **first command after tool startup** (not repeated
during the working session; it returns after `greenlit stop`). The last rule is the most
important one.

## Hard rules

1. **Run `greenlit stop` immediately when the task is done** — otherwise the green screen
   glow and the virtual cursor stay on the user's screen.
2. **Messages to the user go through `telluser "markdown"`** (rounded message window at the
   bottom-right: `# heading`, `- list`, `**bold**`, `` `code` ``, `\n` for newlines;
   draggable / scrollable / resizable). Do not spam the user with long terminal output.
3. IME-sensitive text input: `clip "text"` + `send "[Ctrl] v"`, or `setvalue` (writes
   directly, no focus needed). Web editors (MathQuill / DevTools prompt): `sendpost "text"`.
4. Verify every step: `snapshot --b64` (see the screen) or `gettext` / `js` (read state).
   Never trust a bare OK.
5. Window titles change — re-`activate` with a short substring before acting. UAC prompts
   cannot be automated; ask the user to click them.
6. **Session lock**: only one session may drive the GUI at a time (prevents multiple agents
   from fighting). Hitting the lock returns "another Greenlit session is running" — wait for
   it to finish, or with the user's consent run `greenlit unlock`. The lock expires after
   180 s idle, so it cannot deadlock; `greenlit stop` releases it.

## Core loop

```
waitfor "window" → activate → tree or list element (discover)
→ click / setvalue / send / scroll → snapshot --b64 (verify)
```

Wrap the whole command in single quotes in PowerShell: `greenlit 'click "OK"'`

## Command cheat sheet

| Command | Description |
|---------|-------------|
| `list windows` / `tree` / `list element` | Discover windows and elements (append `--json` for structured output) |
| `waitfor "name" [sec]` | Poll until a window/element appears (default 10 s; waitfor first after launching an app) |
| `find "name"` | Deep-search elements across all top-level windows, prints "window/path \| type \| rect" (space-separated words AND-match) |
| `activate "name"` / `activate ~` | Switch target (like cd) |
| `click "name"` / `click at "(x,y)"` | Click (coordinates must be quoted) |
| `setvalue "el" "text"` | Write text directly (preferred) |
| `send "[Ctrl] a"` / `sendpost "text"` | Chord keys / PostMessage char input for web editors |
| `scroll up\|down [n]` / `drag "name" to (x,y)` | Wheel / drag |
| `dragat (x1,y1) to (x2,y2)` | Coordinate drag; auto-switches to plain window move when starting on a title bar |
| `winmove "win" (x,y)` / `winresize "win" (w,h)` | Move / resize a window (two plain args also accepted) |
| `winmin "win"` / `winrestore "win"` | Minimize / restore a window |
| `snapshot "name"` / `snapshot --b64` | Screenshot (--b64 returns the image inline) |
| `gettext "el"` / `clip` (no arg = read clipboard) | Read text / read clipboard |
| `cdp [url-match] "js"` / `cdpf "file"` / `cdpshot "path.png"` | Browser CDP: run JS / long JS / virtual screenshot (browser must run with --remote-debugging-port) |
| `cdpclick "sel\|x,y"` / `cdpdrag "from" "to"` / `cdptype "text" ["sel"]` | CDP trusted input (isTrusted=true, works on background tabs; selectors auto-scroll into view) |
| `cdpfind "sel"` / `cdptext ["sel"]` | CDP element lookup (tag\|text\|rect) / innerText read |
| `cdptabs` / `cdpactivate "url-match"` | List all tabs (url\|title) / bring a tab to the front |
| `telluser "markdown"` | Message the user (message window) |
| `record [--seconds N] [--fps F]` | Record a window event stream + synced screen frames to `bin\records\` |
| `loadmod "path"` / `unloadmod "name"` / `list mods` | Install / remove / list mods |
| `qq chat "name"` etc. | DLL mods (run inside the engine, arbitrary logic); `qq sendmsg "name" "text"` verifies the chat title before typing |

## Management

- `greenlit status`: engine / autostart status (probes only, never spawns)
- `greenlit stop`: shut the engine down (glow, cursor and message window all disappear; releases the session lock)
- `greenlit unlock`: force-release the session lock (escape hatch when the lock holder is confirmed dead)
- `greenlit install` / `uninstall`: login-autostart config (no UAC)
- Any command auto-spawns the engine when it is offline (ready in ~2 s, no UAC)

## LAN remote control (informed-consent design)

The command surface is identical to local; execution just happens on the controlled
machine's engine. The controlled side stays fully visible: the engine green glow pops on
successful auth, a shared banner window stays up (status + AI message log + a red
**End control** button that kills all sessions), and every command is classified and
audited.

```powershell
# controlled machine
greenlit set password "****"        # pure CLI: verify current password, hidden retype, mismatch errors out (stores salt+hash, never plaintext)
greenlit remote serve --lan         # start the daemon bin\remote\greenlit_remote.exe (--shell required for shell sessions)
# controller
greenlit remote list                # discover LAN hosts (UDP beacon, 6 s)
greenlit remote <ip> tree --password "****"          # any local command can run remotely
greenlit remote <ip> shell "dir" --password "****"   # remote cmd (daemon must run with --shell)
```

Notes: remote commands bypass the local session lock; `shell` is off by default and the
first shell command pops a banner on the controlled screen (auto-closes after 15 s); remote
`telluser` does not open the engine message window, it lands in the shared banner window's
AI log; the audit log lives at `bin\remote\audit.log` on the controlled machine.
