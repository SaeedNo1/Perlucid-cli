# weixin — WeChat adapter template (.egm script mod)

`.egm` is a plain-text macro format: it packages existing easygui commands into one macro
with `$param` substitution. Good for wrapping action sequences; it cannot create new
primitives (for that, write a DLL mod — see `mods/qq`).

## Install

```
easygui loadmod "bin/mods/weixin/weixin.egm"
easygui list mods
```

## Usage

```
easygui wx sendmsg "alias" "text"    :: namespaced call
easygui sendmsg "alias" "text"       :: bare call (first mod defining the macro wins)
easygui unloadmod "weixin"
```

## Notes

- Element names are tuned against the current WeChat version; if interactions such as
  search selection get rejected, follow the qq mod's approach (real list click + verification)
- The loader validates the format and returns detailed errors with line numbers
