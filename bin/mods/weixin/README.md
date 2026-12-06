# weixin — WeChat adapter template (.plmod script mod)

`.plmod` is a plain-text macro format: it packages existing perlucid commands into one macro
with `$param` substitution. Good for wrapping action sequences; it cannot create new
primitives (for that, write a DLL mod — see `mods/qq`).

## Install

```
perlucid loadmod "bin/mods/weixin/weixin.plmod"
perlucid list mods
```

## Usage

```
perlucid wx sendmsg "alias" "text"    :: namespaced call
perlucid sendmsg "alias" "text"       :: bare call (first mod defining the macro wins)
perlucid unloadmod "weixin"
```

## Notes

- Element names are tuned against the current WeChat version; if interactions such as
  search selection get rejected, follow the qq mod's approach (real list click + verification)
- The loader validates the format and returns detailed errors with line numbers
