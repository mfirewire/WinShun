# 界面风格（themes/）

本分支只有一种风格：**精修原生（fluent）**，所有窗口的外观都来自这一个目录。

- QML 里通过 `Theme.look` / `Theme.pick()` 取 token；`Theme.style` 恒为 `"fluent"`。
- C++ 里是 `SystemTheme::uiStyle()`，恒为 `"fluent"`；`SystemTheme::setUiStyle()` 仍然存在，但忽略参数（老调用点、插件与探针都还传它）。
- `Appearance/UiStyle`、`Appearance/GlassTransparency`、`Appearance/GlassClarity` 这些 ini 键不再读写；旧配置里有的话，load 时按 DeadSettings 表清掉。
- 风格与浅色、深色仍然正交：`fluent/` 里要同时给出浅色和深色的 token。

```
themes/
  fluent/   精修原生（Windows 11，跟随系统强调色）—— 唯一的风格，token 全集的定义处
```

## 怎么加载

`Theme.qml` 的 `lookFor()` 只创建 `fluent`；`Theme.look` 是它，`Theme.base` 也是它。新加一个 token 时：

1. 在 `fluent/Look.qml` 里定义，并给它一个默认值（浅色、深色各一）；
2. 在 `Theme.qml` 的 `pick()` 能取到即可，其它 QML 用 `Theme.pick("名字")`。

`Theme.qml` 的 `lookFor()` 对其它名字一律回退到 `fluent`，所以旧代码里 `Theme.style === "liquid"` 之类的判断永远为假，可以放心保留或删掉。
