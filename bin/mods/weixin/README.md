# weixin — WeChat adapter template (.glmod script mod)

`.glmod` is a plain-text macro format: it packages existing greenlit commands into one macro
with `$param` substitution. Good for wrapping action sequences; it cannot create new
primitives (for that, write a DLL mod — see `mods/qq`).

## Install

```
greenlit loadmod "bin/mods/weixin/weixin.glmod"
greenlit list mods
```

## Usage

```
greenlit wx sendmsg "alias" "text"    :: namespaced call
greenlit sendmsg "alias" "text"       :: bare call (first mod defining the macro wins)
greenlit unloadmod "weixin"
```

## Notes

- Element names are tuned against the current WeChat version; if interactions such as
  search selection get rejected, follow the qq mod's approach (real list click + verification)
- The loader validates the format and returns detailed errors with line numbers
