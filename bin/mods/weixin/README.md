# weixin —— 微信适配模板（.egm 脚本模组）

`.egm` 是纯文本宏格式：把现成的 easygui 命令打包成一个宏，支持 `$参数` 替换。适合封装动作序列，不能创造新原语（需要创造原语请写 DLL 模组，参考 `mods/qq`）。

## 安装

```
easygui loadmod "bin/mods/weixin/weixin.egm"
easygui list mods
```

## 使用

```
easygui wx sendmsg "备注名" "内容"    :: 命名空间调用
easygui sendmsg "备注名" "内容"       :: 裸调用（首个定义该宏的模组生效）
easygui unloadmod "weixin"
```

## 注意

- 元素名按当前微信版本实测调优；搜索选择等交互如被拒绝，参考 qq 模组的做法（列表真实点击 + 验证）
- 加载器会校验格式，出错时返回带行号的详细错误
