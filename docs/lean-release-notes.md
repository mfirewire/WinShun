# WinShun lean 发版说明素材（截至 2026-12-14）

基线：上游 v0.87.0（`4e632f25`）。lean 是精简分支，发布说明可按下面两节取用。
“本分支决定”的上游 issue 字段留空——这些是分支自身的取舍，不是上游 issue。

## 一、相对上游剔除的功能与对应提交

| 功能 | 剔除提交 | issue | 备注 |
|---|---|---|---|
| 应用内更新、匿名统计 | `7e5e7b39`（B6b） | — | `Updater`/`UpdateDelta`/`WinShunUpdate.exe`、设置“更新”块 |
| 插件库（浏览/安装/更新/创建） | `b9e5bd20`、`56f07065`、`94da16ae`；探针 `e0108b3d`/`99a28bec` | — | 本地文件夹/`.zip` 装包保留 |
| 启动下载缺失插件（网关恢复） | `286fa144`（安装链）、`651215f5`（更新器瘦身）、`e0108b3d`/`99a28bec`（恢复 UI 与探针） | — | `moveCaptureSettings` 与向导显示的 `moved::name` 保留 |
| 托盘“插件有新版本”入口、`consentNeeded` 死回调 | `cd9cd4c5` | — | — |
| 收藏夹设置页、收藏全局快捷键 | `7e1d0c20` | #619 | 仅收藏夹的全局快捷键 |
| 三种界面风格（只留原生） | `17f36ffc`、`a8de4611`、`0ee44298` | — | `setUiStyle` 留空壳 |
| 捐赠、拾穗计划 | `22b19203`、`c73dedb7` | — | — |
| AI 助手页、MCP 服务、`ws` 命令行 | `ef5b84de`、`10f72514`、`1ffc4110`、`35d65834`、`94da16ae` | — | — |
| 任务栏搜索框（连实现） | `13507134` | — | Win+S 的贴任务栏（`taskbar::Spot`）保留 |
| 15 个未构建插件连源码 | `c09b1545` | — | bookmarks/break/cloudbackup/devtools/expander/explorer-tabs/gestures/kill/localmodel/modelview/ocr-search/semantic/topmost/translate/web |
| 系统开关插件的插件侧 | `c09b1545` | — | `switches-plugin` 只留 `platform/`（app/wsbench 编入）与 `package/` |
| 工具条第二排随鼠标方向靠边 | `7f46c29a`、`853e10e2` | #586 | 用户明确不要 |
| 资源管理器选中文档高亮框 | `9fe8c30a` | #548 | 对应探测 `5a304fdb` |
| 通知提示留下的占位与死回调 | `1948ce33`、`15495c6f`、`de0893e0` | — | `(void)0` 90 处清零；空 connect 与空 lambda |
| 过时文档、图片与孤儿文件 | `bc243ba5`、`04211250`、`1d255d07` | — | 32 路径（12.6 MB 图片 + 旧 third_party/LICENSE + 死测试） |
| 核心/插件边界（功能取舍依据） | `df535192` | #481 | 不是剔除提交，是取舍规则 |

除上表外，早期 R1–R6 的分批剔除见 `git log --oneline 4e632f25..HEAD`：
`56f07065`（只构五个插件）、`d7b877e7`（同步 v0.79.0 时保持剔除）、`07d79a8f`（六个无人用的组件）、
`db93b3fa`、`daeec36b`（R4/R5 审计清理）等。

## 二、v0.87.0 之后从上游选择合入的三项（issue #637 / #698 / #711）

| issue | 内容 | 上游提交 | lean 提交 |
|---|---|---|---|
| #637 | 空格预览：在资源管理器/桌面按空格预览文件 | `090e48af` → `9ccf483e` | `43c8e379`（合并 0.87.0 时保留；此前 #637 曾被误删，2026-12-13 恢复） |
| #698 | 剪贴板保留网页编辑器私有格式（#话题/@提及） | `cc32dc2`（上游提交，本地无此 ref） | `513b3f97`；测试随 `5d8cfed7` 引入 |
| #711 | 剪贴板从 HTML 识别 PowerPoint 表格，粘回仍是表格 | `1fdf87f` + 文档 `8f689d9`（上游提交，本地无此 ref） | `3ff3cba1`；测试与夹具随 `5d8cfed7` 引入 |

三项以外，上游 0.87.0 之后的功能（如 #708 的远端剪贴板延迟渲染、#713 的预览跟随、#694 的
`refused` 诊断）**未合入**；对应上游测试用例在移植 `tests/tst_clipremote.cpp` 时被裁掉，不写进本分支发版说明的“功能”部分。

## 三、口径与产物

- 产物 exe：v0.87.0 + 初始精简 42,252,800 B → 当前 **42,153,472 B**（run 49507939684，f98fc331）；外层 zip 59,746,215 B；payload 201 文件。
- 随包插件四个：`winshun.archive 1.0.3`、`winshun.capture 1.1.77`、`winshun.localsend 1.0.11`、`winshun.tools 1.2.0`。
- 随包预设 `packaging/portable/WinShun.ini` 按本机设置刷新（279 键），不含 NAS 地址与个人路径。
- 本机不跑 ctest；新增的 #698/#711 用例只做静态核对，等下次有 Qt/MSVC 的机器执行。

## 四、已知限制（如实写进发布说明）

1. lean 版本后缀规则（`-lean-年月日`）未实现，CMake 仍是 0.87.0，插件版本未动。
2. `Catalog` 用户目录优先：同版本随包插件不会覆盖用户目录里的旧副本。
3. `PluginSettings` 的“暂存版本/立即更新”是恒空管道（更新器已瘦身为恢复 + claim）。
4. `winshun.sync` 目录保留但不构建（选项默认 OFF）；`tst_shunsync` 与 `tst_pinclipboard` 两个测试目标随选项一起关闭，后者其余非 sync 用例（钉住/WIC/多屏）因此也不在默认测试集。
5. `switches-plugin` 只剩 `platform/` 与 `package/`，合并上游时不能当整目录删除。
