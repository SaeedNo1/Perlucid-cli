# qqmod — QQNT desktop client adapter (DLL mod)

Adapts the QQ desktop client (QQNT, 9.9.x). DLL mods run inside the engine process and can
call every low-level engine primitive (UIA resolution, real input, clipboard, logging) plus
arbitrary Win32.

## Build

```
g++ -std=c++17 -O2 -municode -shared -o bin\mods\qqmod.dll mods\qq\qqmod.cpp -I src\common
```

## Install

Put `qqmod.dll` into `bin\mods\` (the `mods\` directory next to the engine; subdirectories
work too) and restart the engine (`perlucid restart`) to auto-load. Confirm with
`perlucid list mods`.

## Commands

| Command | Description |
|---------|-------------|
| `qq normalize` | Normalize the QQ window to (100,80) 1544x1096 |
| `qq chat "session"` | Open a chat (~4 s: FindFirst locates the list row + instant click + chat title verification) |
| `qq sendmsg "session" "text"` | Open chat + clear the input box + paste and send (IME-safe) |
| `qq search "keyword"` | Paste a keyword into the search box (QQNT search suggestions cannot be automated; reference only) |
| `qq debugsearch "keyword"` | Debug: dump all rects matching the keyword |
| `qq tryinvoke "session"` | Debug: test whether UIA Invoke is accepted |
| `qq phone` | Click the "My phone" entry and dump File Transfer hits (verified dead end) |

Bare macros (`qq chat ...`) are equivalent to the namespaced form; when several mods define
the same macro name, use `modname macro` to disambiguate.

## Why it is built this way (QQNT reverse-engineering findings)

- UIA is read-only: Invoke/DoDefaultAction are all rejected; every interaction must be real SendInput-level input
- The search dropdown is suggestions only — clicks and keys can never open a session (anti-automation); the only reliable way is a real click on a visible row of the session list
- The message input box has no UIA node: after window normalization, fixed-coordinate click + clipboard paste + Enter
- Contacts must be visible in the session list

## Safety

`sendmsg` verifies the chat title before typing (FindAll full match + title-area scan) and
refuses to type when verification fails — it will never type into the wrong chat. For
testing, only use sessions visible to yourself alone (e.g. File Transfer).

## Limitations

- "File Transfer / My phone" are device sessions that never appear in the regular list; all
  three routes (search / My phone / list) fail to reach them. Manually open that chat once
  and `sendmsg` works.
- Suspended system windows can stall UIA desktop-root enumeration (~30 s); the engine guards
  the first path segment against this, but the deep-search fallback can still be slow.
