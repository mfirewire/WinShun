# Win顺 项目约定

## 文档路由（按需阅读）

先按任务领域读对应入口，避免通读无关文档：

| 需求 | 入口文档 |
|---|---|
| 系统拓扑、模块边界与专题架构 | [docs/architecture.md](docs/architecture.md)（路由至 `docs/architecture/` 下 6 份专题） |
| 高频红线与按领域拆分的踩坑指南 | [docs/pitfalls.md](docs/pitfalls.md)（路由至 `docs/pitfalls/` 下 6 份专题） |
| 色彩规范与 4 套主题开发 | [docs/colors.md](docs/colors.md)、[src/app/qml/themes/README.md](src/app/qml/themes/README.md) |
| 插件协议与官方 SDK | [docs/plugins.md](docs/plugins.md)、[src/plugins-sdk/DEVELOPMENT.md](src/plugins-sdk/DEVELOPMENT.md) |
| 手势、对话框兼容 | [docs/design-gestures.md](docs/design-gestures.md)、[docs/dialog-compatibility.md](docs/dialog-compatibility.md) |
| 完整发版流程 | [docs/releasing.md](docs/releasing.md) |

## 功能边界（#481）

- **本体只做核心**：找文件和文件里的字、打开应用和系统设置、剪贴板历史、“打开/另存为”对话框集成，以及它们的速度、稳定性和内存。
- **其余新功能做插件**：改系统状态的命令、各类小工具、对接第三方软件等，先判断能否做成插件（随包或另行装包）；既不属于核心、又不适合做插件的需求不做。“某软件有这个功能”本身不构成理由，要看它解决了本项目用户的什么具体麻烦。
- **修 bug 找根因**：先写能复现的测试，再改实现；同类入口一并检查，不在症状处加特判。

## lean 分支排除清单（合并上游时必须保持删除）

本分支是上游的"精简版"。合并新版本时，**下列功能一律保持删除，不补回它们的依赖**；冲突以 lean 为准，上游新增的相邻代码要适配到"没有这些功能"的状态。

| 功能 | 主要落点 | 依据 |
|---|---|---|
| 应用内更新、匿名统计 | `Updater`、`UpdateDelta`、`src/updater`（`WinShunUpdate.exe`）、`UpdateDialog.qml`、设置"更新"块、`autoUpdate`/`usageReport` | 本分支决定 |
| 插件库（浏览/安装/更新/创建） | 已连实现删除（2026-12-13）：`PluginGallery.*`、`PluginNotesDialog`、更新徽标/横幅、`Plugins/Gallery*` 设置、向导的库兜底；本地装包（文件夹/`.zip`）保留 | 本分支决定 |
| 收藏夹设置页（添加/排序/全局快捷键） | `FavoritesSection`、`#619` 的 `Favorites/Hotkeys`；Q2 最小恢复（2026-12-16，B5.4）：改名/关键词/分组新建改名/圆盘开关在结果列表 tab 1（`FavoritesManageSection`、`FavoriteForm`），新建命令/快捷键、导入导出、排序、添加应用不恢复 | 本分支决定 |
| 三种界面风格 | `themes/brand`、`themes/tactile`、`themes/liquid`；`SystemTheme::setUiStyle` 留空壳、恒 `fluent` | 本分支决定 |
| 捐赠、拾穗计划 | `Donate*`、`Gleaning*`、设置侧栏"拾穗"页 | 本分支决定 |
| AI 助手页、MCP、`ws` 命令行 | `src/mcp`、`src/cli`、`McpServer`、`AiBridge`、`PluginCommands`、`WindowMcp*` | 本分支决定 |
| 任务栏搜索框 | 已连实现删除（2026-12-13）：`TaskbarSearchBox.*`、`TaskbarRoom.h`、设置项、`Launcher::inTaskbarBox`、`tst_taskbarroom`；`taskbar::Spot`（Win+S 贴任务栏）保留 | 本分支决定 |
| 未构建的插件（bookmarks/break/cloudbackup/devtools/expander/explorer-tabs/gestures/kill/localmodel/modelview/ocr-search/semantic/topmost/translate/web） | 已连源码删除（2026-12-13）：15 个 `src/*-plugin` 目录、`plugins/winshun.kill`、14 个 `resources/WinShun*.rc`、顶层 `option`+`add_subdirectory` 块、17 个测试目标与源码、7 个专属校验脚本 | 本分支决定 |
| 插件库自动恢复（启动时按索引下载缺失插件） | 已连实现删除（2026-12-14）：`moved::install/missing/Outcome`、`App::installMovedPlugins`、启动调用与 `recoveryRequested` 连接、`App::setPluginRecoveryState` 与两个成员、`PluginUpdates::setBusy`；`moveCaptureSettings` 保留（`moved::name` 随首启引导删除，2026-12-16）。设置页恢复横幅与其 QML、`PluginSettings` recovery API、`Preview` 的 `--plugin-recovery`/`--legacy-capture` 恢复断言、`--legacy-semantic` 种子、`tools/verify-plugin-recovery.ps1`、`SettingsMotionProbe` 的 gallery 缓存拷贝已删（e0108b3d/99a28bec） | 本分支决定 |
| 首启引导（onboarding） | 已连实现删除（2026-12-16，lean Q1）：Onboarding 类/QML/rail 资源、App 引导分支与成员、Settings [Setup] 字段（load 清除存量键，firstRun 先判）、Preview --onboarding-probe 与 tst_onboarding_*、moved::name；全新 data 直进主界面，截图热键手动录制 | 本分支决定 |
| 系统开关插件 | 已连插件侧删除（2026-12-13）：`switches-plugin` 只留 `platform/`（app 与 wsbench 编入其 5+1 个文件）和 `package/`，`PluginMain/SwitchProtocol/SwitchService/stub/CMakeLists` 删除；随包规则与 `tst_switchplugin` 一并删除 | 本分支决定 |
| 工具条第二排随鼠标方向靠边 | `AnnotateToolbar.atEnd`、`CaptureOverlay.chooseEnd/rowX`（`#586`） | 用户 2026-12-11 明确不要 |
| 资源管理器选中文档高亮框 | `platform/SelectionMark.*`（`#548`） | 本分支决定 |

规则：

1. 合并时逐个检查上表关键词；发现回流（文件、符号、设置项、文档章节）立即删除，不"先合并再处理"。
2. 上游新功能默认保留；只剔除**依赖上表组件**的部分，并在本表登记新条目（写 issue/commit 与文件）。
3. 删除后跑一次回流审计：`grep -rn` 上表符号，确认只剩注释；再构建。

## 工作方式与安全边界

- **端到端推进**：对已授权的实现、修复与整理任务，直接推进到构建与对应验证完成，不在常规可逆决策上停顿反问。
- **高风险先确认**：退出或替换用户运行中的 Win顺、改动用户 `data`、执行破坏性清理，或对外推送与发版前先确认。
- **不干扰运行中的实例**：UI 验证优先用 `--preview-* --renderer d3d11` 离屏出图；临时实跑使用隔离 `--profile <dir>`（并在 `[Launcher]` 设 `ExplorerMenu=false`、`UriProtocol=false`）及独立 `-OutputDir`。
- **删除与目录链接（硬规则）**：递归删除会顺着联接删掉它指向的内容且不经回收站。测试里的链接只能指向测试自己建的数据，绝不指向真实盘根、卷名、用户目录或系统目录，建联接只用 `tests/TestJunction.h` 的 `makeJunction()`；递归删除只针对自己创建并核对过绝对路径的目录，删前先单独删掉其中的链接。测试超时、卡住或清理异常时立即停止，按文件级证据核查损失；无法证明没删时如实告诉用户可能已删除文件，不报“没事”。动到这类代码或做这类清理前必读 [测试与清理的文件安全](docs/pitfalls/installer-build-and-testing.md#测试与清理的文件安全)。
- **按需测试**：只运行本次改动涉及的 `ctest -R` 或 `scripts/build.ps1 -Tests` 套件（发布也一样），不跑全量测试。

## 开发流程（每次改动照此执行）

1. **定范围与口径**：把需求拆成保留 / 剔除 / 新增；删功能的逐项确认；规则冲突先问清，不替用户决定。
2. **只读盘点**：列出引用闭包——符号、文件、设置项、QML、CMake、脚本、测试、文档——并给出数量与 file:line 证据。合并上游时逐文件对比上游版本，差异先归为"排除清单"或"漏并"两类。
3. **写计划并自审**：逐条编辑清单（删 / 改 / 留、影响面、验证方式）；自己先过一遍编译风险（QML 类型解析、CMake 清单、C++ 声明与定义、资源、单例）、运行时风险（导航、滚动、持久化、快捷键、探针）与遗漏引用。
4. **第三方审核（只读）**：由实施者以外的第三方（独立评审者或独立评审 agent）审计划，**自审不能替代**；覆盖构建与类型、行为回归、范围与残留三方面（这是检查范围，不是要求三个评审者）；必须指出"计划未提到但会编译失败"的引用；不通过先改计划。
5. **本地实施与静态自检**：删块按花括号配对定界，不找"下一个 `}`"；改完查括号平衡、符号零残留、CMake 引用的文件存在、QML 属性与 `required property` 对得上；合并场景把第 2 步归出的"漏并"一次补齐，并顺着失败点或缺失声明查同类（同一 API 的其余调用点、同一特性的配套文件），不留零散修补。
6. **成组提交、一次推送**：同一目的的多个改动攒成一组提交（一次合并连同其附带回退、一次功能调整连同文档），只 push 一次。
7. **CI 门禁**：等 `success` 再进下一步；**构建进行中不推送**。红了先判断归属：能干净回退且不牵动其他验收项，就回退恢复绿；否则以失败点为线索把同类问题一次修全，经第 4、5 步复核后一次推送，不走"只修 CI 报的那一行"。
8. **产物验收与第三方审计**：绿后取最新一轮产物，仍由第三方（非实施者）审 diff 与产物，覆盖构建 / 行为 / 残留三方面（exe 字节数、包内文件、回流 grep、文档口径），出带证据的审计报告。

> 这八步是 2026-12-04 六步流程（计划 → 自审 → 第三方审核 → 改 → CI 绿 → 第三方审计）的展开，不是两套规则：自审在第 3 步、第三方审核在第 4 步、CI 门禁在第 7 步、第三方审计在第 8 步；这里的"第三方"指实施者以外的人或独立评审 agent，自审不能顶替。新增的是只读盘点、成组提交一次推送、构建中不推、先审核后推送。

硬规则：

- 一次一推；构建中不推；产物只在 `success` 后取（nightly.link 只服务最新一轮，构建中必 404）。
- 不拿 CI 当编译器：本地能静态查出的（符号、括号、CMake、QML、测试引用）先查，CI 只是最终门。
- 纯文档改动并入下一轮代码推送，不单独烧构建。
- 结论必须带证据：字节数、run id、grep 结果、文件路径。
- 失败不粉饰：说清失败点归属（哪次改动引入），不混进下一轮。
- 先审核后推送：计划与产物都要经第三方审核，自审只算准备；红了不走"只修该点"，而是以失败点为线索把同类隐患（跨文件声明、同特性配套、被删功能残留、同一 API 的其余调用点）一次修全，复核后再推。

## 工作区整洁与文档卫生

- **产物目录**：日常构建放 `build/<配置>`；任务级构建、探针、日志和临时配置放 `build/<任务名>/`；便携包与测试部署放 `dist/<任务名>/`；独立源码用 `.worktrees/<任务名>/`（仅在成果已保存且工作树干净时用 `git worktree remove` 回收）。
- **临时目录自清理**：由创建者用 `try/finally` 覆盖成功与失败路径回收；确需写入项目外时记录完整路径并在收尾清理。
- **清理前核对**：核对绝对路径、目录链接目标、运行中程序与用户数据；只清本项目的可再生成产物，保留源码、未提交修改、诊断原件、截图原始素材与正式文档。收尾检查 `git status --short`。
- **验证证据精选**：需保留的验证放 `docs/validation/<任务名>/`（不平铺在 `docs/` 根目录），仅放精选 README、关键截图（单图 ≤ 300 KB，必要时裁剪或转 JPEG）、日志关键片段与小型结果文件，单目录 ≤ 5 MB。原始截图包、录屏 GIF、全尺寸原图和整份日志不进仓，放素材项目或 issue 附件并在 README 注明；已入库历史不重写。
- **现行状态文档**：`docs/architecture/` 与 `docs/pitfalls/` 只维护当前有效的设计与避雷要点；改实现时原地更新，不往文档顶部或末尾追加按日期记录的排障日记或原始压测表。

## 编码（不出乱码）

- 文本文件一律 UTF-8；含中文的 PowerShell 脚本（`.ps1`/`.psm1`/`.psd1`）带 UTF-8 BOM；`.bat`/`.cmd` 仅用 ASCII。
- C++ 字符串走 `QString`（`u"..."_s`）与 `W` 后缀 Win32 API，不用 `A` 后缀调用。确属系统代码页的 `fromLocal8Bit`、`CP_ACP`、`CP_OEMCP` 等例外须登记到 `tests/tst_encoding.cpp`，改动涉及时跑 `ctest -R ^tst_encoding$`。详见 [乱码与编码](docs/pitfalls/installer-build-and-testing.md#乱码与编码)。
- 始终在 PowerShell 中编译，进 MSVC 环境用 `scripts/devshell.ps1`；命令输出乱码时先按正确编码重读再判断。

## 界面与图标

- 界面保持紧凑、现代化、简洁，与 Win顺 现有 4 套主题（浅/深）风格一致；颜色统一取自 `Theme.qml`，按 100%–175% 缩放检查实际像素。
- 自有功能图标统一优先复用 Phosphor（PH）图标库（主程序、官方插件与各主题通用）；“复制完整路径”保留现有自定义设计。
- PH 无合适图标时，按 PH 的网格、线宽、端点、转角、留白与视觉重心在统一图标入口补绘，保持 Regular/Fill 一致，不在不同页面或主题中各画一套。品牌 Logo、系统文件/应用图标和用户图片保留原来源；历史自绘或标题栏字形不构成新增例外，涉及时按本规则收敛（源码中 Segoe 编号可保留兼容别名，以映射后渲染的 PH 图标为准）。

## 发布新版本

用户说“发布新版本”“发新版”等即执行完整发版流程，**文档与新版截图更新均为必做项**（明确的范围限制优先）。完整步骤见 [docs/releasing.md](docs/releasing.md)，核心门禁如下：

- **提交与代码核对**：先查未提交修改、近期提交与最新 Release；按功能拆分有意义的 commit，只提交已授权改动，保护无关编辑与用户数据。
- **文档与截图**：按实际实现与验证结果同步中英文 README、[docs/使用说明.md](docs/使用说明.md)、[docs/features.en.md](docs/features.en.md)、发布说明及涉及的插件协议/SDK 文档。用 [tools/screenshots/README.md](tools/screenshots/README.md) 实拍受影响界面，保留品牌封面规范（Logo、LingCore 署名、标题、副标题、背景及底部文字；1440×1440 JPEG 质量 96 关闭色度抽样；README 只放含“关注我”的 `cover.jpg`，其余放 [docs/截图.md](docs/截图.md) 分组 `width="49%"` 两列排列）。
- **构建与实测**：执行相关构建、按需测试及新功能实测。本分支只出便携包（CI zip），无安装器、无应用内更新；未跑项在验证记录如实说明。验证失败或存在阻塞时不发布。
- **同步官方插件（本分支不做，保留给上游）**：逐个比对官方可选插件源码（含编译进去的 `src/app`、`src/capture`、`src/core` 共享文件）与插件库已发布版本；有变化就升版、从干净提交构建并发布到 `LingCore/WinShun-plugins`，更新 `plugins/<id>.json` 并核对线上 index（新增权限须注明需用户确认）。
- **主仓发版核验**：发布到 `LingCore/WinShun`，核对附件、SHA256、版本与标签提交一致；用户单次要求只发布一次。
