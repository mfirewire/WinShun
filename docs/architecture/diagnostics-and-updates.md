# 运行诊断、配置与验证入口

本文汇总 Win顺 当前实现中的配置与数据目录布局、运行诊断与隐私边界、更新方式（无应用内更新）、命令行与验证/基准入口，以及参考性能基线。发布操作流程见 [releasing.md](../releasing.md)，常见排障见 [pitfalls/installer-build-and-testing.md](../pitfalls/installer-build-and-testing.md)。

## 1. 配置、数据目录与便携模式

### 1.1 目录模式与文件布局

Win顺 在读取任何设置之前按以下优先级确定目录：

1. **`--profile <目录>`**：隔离模式（用于截图脚本、测试与探针），配置存 `<目录>\WinShun\WinShun.ini`，其余数据直接存 `<目录>`；重启时自动透传绝对路径。
2. **便携模式**：未指定 `--profile` 且 `WinShun.exe` 同级存在 `data\` 目录时，`Settings::portableFolder()` 将其作为 profile（设置位于 `data\WinShun\WinShun.ini`）。便携 ZIP 预置空 `data\`（无 README）；本分支只有便携 zip，没有安装包。**判断“是不是便携版”要看 profile 是否就是那个 `data\`（`Settings::isPortableProfile`），不能看有没有 `--profile`**：重启（托盘重启、改渲染器、还原备份）和管理员直读的提权启动都会给新进程补一个指向同一文件夹的 `--profile`，只认“没有 `--profile`”会让重启后的便携版丢掉 `removedByDeleting`，设置里的“删除便携版”随之消失（#655）。
3. **标准安装模式**：配置存 `%APPDATA%\WinShun\WinShun.ini`，运行数据存 `%LOCALAPPDATA%\WinShun\`。

| 文件 / 子目录 | 默认位置（便携/`--profile` 均在数据目录内） | 职责与说明 |
|---|---|---|
| `WinShun.ini` | `%APPDATA%\WinShun\` | 全部用户设置，支持手改即时生效；缺失键补写默认值 |
| `state.ini` | `%LOCALAPPDATA%\WinShun\` | 窗口几何与易失状态（`Placement`、`SavedWindowSize`、上次范围/预览展开等） |
| `favorites.json` | `%LOCALAPPDATA%\WinShun\` | 收藏夹（启动器与对话框共用）；损坏时旁存 `favorites.json.bad` |
| `dialogs.json` | `%LOCALAPPDATA%\WinShun\` | 自绘文件对话框规则（`DialogRuleStore`），监听变更热重载 |
| `sync\state.json` | `%LOCALAPPDATA%\WinShun\sync\` | 多台电脑同步的账本（`SettingsSync`/`SettingsSyncFiles`）：每个设置项、收藏、分组的值与最后改动时间。共享处每台电脑只写自己的 `WinShun-sync-<设备>.json`，按项合并（后改的赢；刚开启时的值让给任何改动和更早开启的电脑）。新增设置项默认跟着同步，**只属于本机的键要加进 `SettingsSyncFiles.cpp` 的 `kLocalSections`/`kLocalKeys`**。只剩同步盘文件夹（即备份文件夹）由本体读写；云备份插件已删，云端搬运路径恒关（`configure(..., cloud=false)`）。关掉开关即清空账本。 |
| `update.ini` | 数据目录 | `[PluginUpdates]` staged 状态（启动 `prepare` 处置，见 §3）与提权标记；上游的更新检查/跳过版本/统计字段是存量惰性键，不再写入 |
| `index.bin` 与 `content\` | 默认在数据目录，可由 `[Index] Folder` 迁移 | 文件名索引快照、`content\*.grams`（内容索引段）与 `content\*.texts`（文档正文） |
| `clipboard\` | `%LOCALAPPDATA%\WinShun\clipboard\` | `clipboard.db`、`images\`、`projects\`、OCR 崩溃哨兵文件 `reading-picture`；手动备份为单个 ZIP（`ClipBackupFiles`），还原时先解到旁边的 `clipboard.restore\`，下次启动在打开历史前整体换入 |
| `WinShun.log` / `.old.log` | `%LOCALAPPDATA%\WinShun\` | 运行警告/错误日志（`WINSHUN_LOG_INFO` 开 info 级）；`RepeatFilter` 折叠 10 秒内超 3 次重复消息 |
| `diagnostics\` | `%LOCALAPPDATA%\WinShun\diagnostics\` | `events*.jsonl`、`crash.txt` 与固定导出包 `WinShun-diagnostics.zip` |

INI 文件（`WinShun.ini`、`state.ini`、`update.ini`，截图插件的 `capture.ini` 与其 `state.ini`）不在界面线程落盘：`platform/IniStore` 一个写线程按请求顺序写，`QSettings` 等锁文件（最长 30 s）只卡写线程。`state.ini`、`update.ini` 经 `ini::Store::of(file)` 在内存读写；`Settings::save`、面板列、截图设置交 `ini::write`，`Settings::load`/`CaptureOptions::load`/`PanelColumns::load` 先等本文件已排队的写完（≤3 s），`App::reloadSettings` 在自己的写未完成时跳过；退出时 `main()` 最多等 10 s，插件 5 s。

### 1.2 `WinShun.ini` 节区总览

具体键名、类型、默认值与迁移逻辑均以 **`src/app/Settings.h`** 与 **`src/app/Settings.cpp`** 为唯一事实来源：

| INI 节区 | 管理内容 |
|---|---|
| `[Setup]` | 已删（首次引导移除）：存量键 load 时清理（`DeadSettings` 表） |
| `[Launcher]` | 呼出方式（双击修饰键/热键/游戏与全屏暂停/排除应用）、渲染器（`d3d11`/`software`）、文件管理器、文件对话框跳转/搜索框、文件夹打字与空白处菜单 |
| `[Results]` / `[Panel]` | 排序与起始列表、优先文件类型、导航（数字键/字母直达/打开热键）、预览、默认终端、搜索面板列与空输入行为 |
| `[Favorites]` | 拖放圆盘（`DropPie`）开关与热键占用提示标记 |
| `[FileTypes]` / `[QuickFilters]` | 文件类型筛选条与搜索面板侧栏自定义快捷筛选 |
| `[Appearance]` | 主题、圆角、语言、界面大小、托盘图标风格、自定义字体、最大行数（`UiStyle`/`DonateOnGleaningPage` 存量键 load 时清理） |
| `[Proxy]` / `[Backup]` | WinHTTP 代理；配置备份目录（`[Update]` 已删，存量键 load 时清理） |
| `[Index]` | 排除路径/名称/类型/模式、盘符与可移动盘、索引方式（`Access`）与范围（`Scope`/`Folders`）、自定义索引位置（`Folder`） |
| `[Apps]` / `[AppNames]` | 便携软件文件夹与隐藏的程序；用户给应用起的别名（按启动路径） |
| `[Content]` | 内容搜索与文档提取开关、纯文本扩展名、四类文件大小上限、内容索引开关 |
| `[Clipboard]` | 历史开关、Win+V/自定义/纯文本粘贴热键、`PlainByDefault=false`（默认关：开后点击/双击/`Enter`/数字键/快速粘贴键粘贴文字去掉格式，`Shift` 反向，`Clipboard::pastesPlain` 唯一判定）、保留策略、图片/截图收录策略、排除应用、布局与交互 |
| `[Taskbar]` | Win+S 接管、开始菜单打字、托盘左右/中键动作 |
| `[Shares]` / `[Network]` | 网络共享路径数组；核对周期、并发数与 NAS/macOS 专用排除项 |
| `[Plugins]` / `[Plugin.<id>]` | 开发者模式、常驻上限；各插件启用状态、已确认权限、自定义关键字与设置项（`Ai=` 存量键只读不写，首次保存即消失）（`password` 类只存 Windows 凭据管理器，不写 INI） |
| `[WebSearch]` / `[Capture]` / `[PasteFile]` | 旧版网页搜索兼容键（现存 `[Plugin.winshun.web]`）；截图历史关键词 `jt`（插件配置在 `capture.ini`）；粘贴为文件开关 |

- **自定义索引位置（`[Index] Folder`）**：`indexfolder::onExternalDisk` 仅接受内置硬盘（排除可移动盘、USB/SD/MMC/1394 总线及支持热插拔的外置控制器）；`IndexService::moveTo` 后台校验空间、复制刷盘、原子切换并清理旧文件，目标卷离线时临时回退默认目录。机械盘上的内容索引经 `IndexService::prewarmSoon` 以 `IoPriorityHintLow` 限速预读，内容查询先 `pinIds` 再释放文件索引读锁。
- **便携版迁移与单实例锁顺序（`src/app/main.cpp`）**：先解析路径与 `storedRenderer()` → 获取单实例互斥量 **`Local\WinShun.Instance`**（已存在则 `WM_COPYDATA` 转发并退出）→ **拿到锁之后**才执行 `copyIntoPortable()`（首次启动从 `%APPDATA%`/`%LOCALAPPDATA%` 复制配置与数据，跳过日志与 Qt 缓存）与 `Backup::applyRestored()`。绝不可将 `copyIntoPortable()` 移到单实例锁之前，否则会与运行中的安装版争抢打开文件。
- **退出兜底（`platform/ExitWatch.h`）**：事件循环结束后开始计时，收尾（保存索引、插件退出、拆窗口）30 s 仍没完成就不再等：在看守线程上写完设置（最多 5 s）、放开单实例锁、启动要求的重启，最后记 `Exit: still closing after 30 s` 并结束进程。按时完成则照常往下走；两边只会有一边做，`tst_exitwatch` 核对。

## 2. 运行诊断与隐私边界

### 2.1 `DiagnosticLog` 轮换与导出白名单

`ws::diagnostics::Log`（`src/core/DiagnosticLog.*`）仅由主实例初始化，写入 `<数据目录>\diagnostics\` 下的 UTF-8 JSONL：

- **容量预算**：固定 3 份 `events.jsonl` / `events.1.jsonl` / `events.2.jsonl`，单文件 ≤ **1 MiB**，单条 ≤ **8 KiB**（超长自动截断并保持合法 JSON）。写入前检查轮换，轮换失败放弃写入；写入与 `snapshot()` 共锁无交错。初始化、写入与导出时清理超过 **7 天**未更新的这 3 份日志及固定诊断包，不触碰其他文件。
- **后台导出**：设置 › 常规导出按钮在后台 `std::jthread` 调用 `Diagnostics::exportArchive`（`src/app/Diagnostics.*`），通过 `QSaveFile` 原子替换固定路径 `WinShun-diagnostics.zip`。

| 压缩包路径 | 来源与裁剪预算 |
|---|---|
| `events*.jsonl` | 主实例 `DiagnosticLog::snapshot()`（每份 ≤1 MiB） |
| `app/WinShun.log` / `.old.log` | 各取末尾 **1 MiB** |
| `app/plugins.log` | 取末尾 **256 KiB**（插件输出可能含路径） |
| `capture/events*.jsonl` | `plugins/winshun.capture.data/diagnostics/`（每份 ≤1 MiB） |
| `service/service.log` / `.old.log` | 索引服务目录，各取末尾 **1 MiB**（不可读时列于 `unavailable_logs`） |
| `summary.json` | 版本/OS/权限、`plugins`（仅 id/version/enabled）、`display`、索引与磁盘状态（`drives`：每个本地盘符的类型、外接、`subst`、文件系统、未就绪错误码和是否在索引里，配 `index_scope`、`index_drives_setting` 查“某盘的文件搜不到”）；`memory`（导出时的“运行状况”分块：各进程、主进程按用途（含归还时留下的 `kept`）和按页类型，以及句柄、GDI/USER 对象、峰值与运行时长，`HealthMonitor::snapshot`）、`idle_trim`（内存没归还的原因：唤醒后保留、后台在忙、有窗口在用，及上次归还；`held` / `held_since` 是上次归还以来闲置检查时挡住归还的原因和起始时间，运行状况页显示的也是这一份，`IdleTrim::account`；`available_mb` 为可用物理内存，`stayed_after_trim_mb` 为上次归还后留下的私有工作集）、`hotkeys`（各插件已注册的快捷键 `plugins`、注册失败的 `plugin_refused`、Win+Shift+S / Win+V 接管状态与资源管理器是否已放开 S、V，`PrintScreenKeyForSnippingEnabled` 的值：查“截图快捷键按了没反应、弹出的是系统截图”）、`security`（安全软件与近 14 天拦下 Win顺 文件的事件） |

> **隐私底线（永不记录、永不入包）**：`WinShun.ini`、系统凭据、剪贴板正文/图片载荷/哈希、文件索引原件、文档正文、搜索词与历史、MCP/插件对话、窗口标题、OCR 文字、原始按键内容、屏幕事件中的显示器名称。

### 2.2 显示渲染、卡顿与崩溃保护

- **显示自检（`DisplayDiagnostics` / `TextCheck` / `DisplaySetup`）**：记录 `ui-font`、`screens`、`graphics`/`graphics-error`（含 `capture-overlay-<n>`）、`power`、`fonts-changed`（2 秒节流）与 `font-database-changed`。`TextCheck` 每 10 分钟最多自检一次最近使用的 6 个高亮字体（对固定样例 `textcheck::sample()` 按横坐标比对字形编号）。若自检正常但屏幕错字，故障在渲染线程字形纹理缓存层。导出时 GUI 线程采集 `display`，后台 `platform/DisplaySetup` 补充 `monitors`、`graphics_settings`、`driver_settings` 与近 14 天 `display_events`（含 Display 4101 TDR）。
- **`UiStallWatch` 无锁取栈**：主程序每 2 秒探测（空闲 1 分钟暂停、排除睡眠），2 秒未应答立即写 `ui-stall`（≤48 帧，仅 x64）；截图插件在遮罩期间每 100 ms 探测、300 ms 触发；两者首次采样都同步抓其余线程去重调用栈分段写入 `ui-stall-threads`。仅对 Windows 系统目录模块附加 4 KB 内最近导出函数名。**硬约束**：暂停目标线程期间仅拷贝 ≤256 KB 栈顶即刻放行，离线回溯，暂停期间绝不分配内存、查表或写日志。
- **`CpuBusyWatch` 空闲时占处理器（`platform/CpuBusy.*`）**：主程序独立线程每 10 秒读一次进程处理器时间（一个数，睡眠期间不算）；连续 3 次都 ≥ 0.5 个核才写 `cpu-busy`，随后用 0.5 秒量各线程用时，取最忙的 6 个各读 3 次调用栈（去重，≤16 帧），每个线程一条 `cpu-busy-thread`（单条不超 8 KB）；持续期间每 10 分钟再写一次，结束写 `cpu-busy-end`，每次运行 ≤8 段。`counted` 是期间各窗口画了多少帧：`DisplayDiagnostics::countFrames` 用应用级事件过滤器在每个 Qt Quick 窗口建原生窗口时接 `frameSwapped`（渲染线程上原子计数，按 `objectName` 或 QML 类型名归并），`summary.json` 的 `display.frames_drawn` 是启动以来的累计。首次建索引、读文件内容这类本来就久的活也照记，看调用栈区分。读栈与 `UiStallWatch` 共用 `platform/ThreadCalls.*`，硬约束相同。
- **`GraphicsLoss` 与 `DisplayPulse`**：截图遮罩期间统计 `sceneGraphInvalidated`（`graphics_lost`）与光标屏 `D3DKMTWaitForVerticalBlankEvent` / `DwmFlush` 最大间隔；`DisplayPulse` 析构不 `join`（防驱动等待阻塞退出）。
- **`CrashRecord`（`src/app/platform/CrashRecord.*`）**：拦截 `abort()`/`std::terminate` 与未处理 SEH，**仅用栈缓冲与 Win32 API** 写 `diagnostics\crash.txt`（原因、异常、线程、`activity`、≤64 帧），下次启动转为 `app-crash` 并删除。`qFatal` 直接 `__fastfail` 不经 `abort()`，记录在 `WinShun.log`。
- **剪贴板 OCR 崩溃守卫（`Clipboard::takeCrashedReading`）**：读图前写 `clipboard\reading-picture`，完后删；重启残留时首次后置重试，连续两次永久跳过并记 `clipboard-picture-not-read`。

### 2.3 诊断事件速查表

| 事件名 | 来源 | 核心内容与频控 |
|---|---|---|
| `app-start` / `app-crash` | `main.cpp` / `CrashRecord` | 启动环境与权限；上次闪退原因/线程/`activity`/调用栈 |
| `download` | `download::fetch` | 每个从网上取的文件一条（OCR 组件等）：文件名、给出文件的那个源的主机名和它是第几个源、字节数、耗时；排在它前面没给出文件的各个源记在 `failed` 里（主机名、原因、收到的字节数、耗时），全部失败时 `ok` 为 false。用户取消的和本机文件不记。只进这里，不往 `WinShun.log` 写（那里不收 info 级别，全部失败时调用方自有一条 warning） |
| `app-message-repeated` | `RepeatFilter` | 10 秒内重复超 3 次的 `WinShun.log` 折叠计数 |
| `index-save` | `IndexService::saveInBackground` | 运行中每次写成的整份保存：原因 `why`（`walked`/`garbage`/`journal`/`documents`，见 `core/SaveDue.h`）、距上次保存 `minutes_since`、期间 USN 日志量 `journal_kb` 与新读文档数 `documents`、耗时 `took_ms`（含压缩整理）；遇到遍历进行中而跳过的不记 |
| `content-*` | `ContentIndexer` | 轮次起止、限速、直读/回退、30 秒吞吐、最久 8 项活动槽、>3 秒慢读（每轮前 8 次） |
| `ui-font` / `screens` / `graphics` / `graphics-error` / `power` / `fonts-changed` / `font-database-changed` / `text-check` | `DisplayDiagnostics` / `TextCheck` | 字体、屏幕参数、显卡驱动、场景图错误、睡眠与字形自检 |
| `launcher-lost-front` | `App::logLauncherLostFront` | 搜索框刚呼出（1.5 秒内）前台就被别的窗口拿走：拿走它的窗口类与程序、其间有无输入和按键，以及当时搜索框自己的窗口状态（可见 / 禁用 / 最小化 / 被隐藏 `window_cloaked`、是否在某块屏上、句柄是否还是呼出时那个、Qt 是否认为可见和已显示、鼠标是否在窗口内及鼠标下是哪类窗口、屏幕数）；每次运行至多 20 条 |
| `screen-scale-reread` | `App`（`platform/ScreenScale`） | Qt 记的屏幕缩放与显示器实际缩放不符（睡眠时被记成 100%），已让 Qt 重读：`when`（`resumed` / `launcher` / `clipboard`）、`stale_screens`、`qt_told` |
| `capture` / `capture-stall` / `capture-cursor-hidden` / `capture-overlay-stretched` | `Capture` | 截图耗时、结果、GUI 阻塞 >150 ms（每次 ≤5 条）、`graphics_lost`、脉冲间隔、`overlays_made`（遮罩没有预建好、在冻结画面后现建，首次截图慢的主因）、`graphics_made`（遮罩的显卡设备这次重建：2 分钟没截图（启动预热后一直没截过则 15 秒）后放掉了，约慢 0.2 s）；遮罩缓冲区与窗口尺寸不一致（冻结图被拉伸、发糊，#510）时记缓冲区、窗口、逻辑尺寸与 DPR（每次运行 1 条） |
| `capture-hotkey-held` | `CaptureApp::hotkey` | “游戏和全屏程序里按截图快捷键”拦下了一次截图类快捷键（主要是“再按一次”；“不响应”时快捷键已经放开，一般没有记录）：键名与前台全屏程序名（“按了没反应”时与 `summary.json` 的 `hotkeys` 对照） |
| `ui-stall` / `ui-stall-end` / `ui-stall-threads` | `UiStallWatch` | 界面无响应调用栈、CPU 耗时、`busy`；首次采样同时记其余线程去重后的调用栈（主程序与截图都记：界面线程等渲染线程时，要看渲染线程在等什么） |
| `cpu-busy` / `cpu-busy-thread` / `cpu-busy-end` | `CpuBusyWatch` | 持续 30 秒以上占 ≥ 0.5 个核：已持续 `seconds`、平均 `cores`、逻辑处理器数、期间各窗口帧数 `counted`；最忙线程逐条记线程名、0.5 秒内用时 `ms`/`of_ms` 与调用栈 `calls`；结束时记总时长与 `cpu_seconds`（“空闲时占用高、风扇转”先看这里：`counted` 里有窗口一直在涨就是它在不停重画，没有显卡驱动的机器上每帧都由处理器画） |
| `settings-lock-wait` | `main.cpp`（`ini::setLockReporter`） | INI 写线程等 `<文件>.lock`：被占满 1 s、30 s 及放开时各记一次（文件名、`waited_ms`、锁文件写的 `lock_pid`/`lock_program`、Restart Manager 查到的占用进程 `holders`）；无人占用的残留锁当场删除并记 `leftover`（每次运行 ≤5 条） |
| `trigger` | `TriggerJournal` | 呼出全链路（`source`/`queue_ms`/`action`/`front`/`seen_ms`/`faults`/`trimmed`/`helper`/`raw_input`/`tap_from`/`queued_ms`）；显示分段 `show_ms`（界面线程同步准备）/`arm_ms`（到 `FrameReveal::arm`）/`frame_ms`（`arm` 到揭开遮罩），200 ms 兜底揭开带 `timeout: true`；`idle_s` 距上次显示或隐藏，`private_mb`/`working_mb`/`ws_delta_mb` 为按下时内存与到显示时的工作集增量；`seen_ms` ≥ 1000 的带 `hard_faults`（期间从磁盘读回的缺页数）；显示后落盘，异常/慢/超时 ≤30/h，正常前 5 条后每 10 分钟 1 条 |
| `idle-trim` / `key-helper` | `IdleTrim` / `ServiceKeyListener` | 空闲内存交还（归还结束后一条：归还前 `private_mb`、保留热页 `keep_mb`（`HotPages`）、归还后仍驻留 `stayed_mb`、系统内存占用 `memory_load` 与可用物理内存 `available_mb`，系统内存紧张（已用 ≥ 70% 且可用 < 4 GB，`IdleTrim::shortOf`）时带 `short_of_memory: true`，这时 `keep_mb` 还含一次使用要用的页和文件名索引，并带锁在内存里的 `pinned_mb`（`PinnedPages`，被拒时 `pin_refused` 为错误码；只锁页、没有归还的那次带 `gave_back: false`）；中途被唤醒为 `stopped`）/`held: resumed`；UIAccess 按键助手状态 |
| `double-tap-near-miss` / `double-tap-dropped` | `KeyListener` / `TapTeller` | 双击未成立原因与干扰类别、延迟/让位丢弃（合计 ≤30/h，不记具体键） |
| `clipboard-picture-not-read` / `clipboard-key-routing-*` | `Clipboard` / `KeyRouter` | OCR 连崩跳图尺寸；剪贴板按键转发与未接管原因统计 |
| `clipboard-hidden` | `App::hideClipboard` | 剪贴板面板每次隐藏的原因 `why`（`asked`/`inactive`/`clicked-away`/`routed-front-moved`/`lent-front-moved`/`display-lost-focus`/`front-refused`）、显示了多久 `shown_ms`、是否转发按键、打开时前台是否全屏/独占全屏、是否因此直接拿了焦点 `focus_taken`、目标窗口是否已最小化或消失、此刻前台是哪一类窗口 `front_taker`（`none`/`ours`/`target`/`shell`/`other`：没有、Win顺 自己的、打开时那个程序的、桌面或任务栏、别的）；不记窗口标题与程序名 |
| `clipboard-over-exclusive` | `App::showClipboard` | 在独占全屏的游戏上打开：面板不转发按键而直接拿焦点（Windows 10 上不拿焦点的窗口不会让游戏退出全屏，面板看不见，#452）；`front` 为是否拿到前台，拿不到随后有 `clipboard-hidden` `why=front-refused` |
| `clipboard-kept` | `App::routedForeground` / `App::takeClipboardFrontBack` | 面板没有因前台变化收起（#452）。不带 `from`：面板不抢焦点地盖住全屏窗口（未被识别为独占全屏）、对方因此退出全屏并最小化，面板接过焦点；`from=inactive`：在独占全屏游戏上拿了焦点后，游戏退出全屏时前台又被游戏自己、桌面或任务栏拿走，面板拿回前台，`taker` 为拿走前台的那一类（同 `front_taker`）。都记 `shown_ms`、是否独占全屏 `over_exclusive`、是否拿到前台 `front`（拿不到则照旧收起，随后有 `clipboard-hidden`） |

## 3. 更新方式

本分支**没有应用内更新**：不检查、不下载、不推送、无增量包、无匿名统计，插件也没有后台更新（无插件库）。升级 = 手动下载新便携 zip、覆盖解压（不动 `data\`，设置与数据保留）；发布操作见 [docs/releasing.md](../releasing.md) 与 lean 发布说明。

- **插件 staged 存量（`PluginUpdates::prepare`，启动时、Host 之前）**：修复中断的交换、清扫用户/随包目录的移除占位；逐条处置 `update.ini` 的 `[PluginUpdates] Staged*` 记录——已删官方插件的 staged 永不应用（记录与 stage 文件夹一并删）、记录无效/插件已不在/版本对不上/审查不过一律丢弃、放入失败下次启动重试一次（`StagedTries` 到 2 丢弃）；无记录命名的 stage 文件夹清扫。库时代的 `Updated*`/`Dismissed` 记录无人读，`prepare` 清掉且不再写。安装期间的互斥是 `claim`/`release`。
- **死键清理**：`Update/*`、`Appearance/UiStyle`、`Appearance/DonateOnGleaningPage`、`Launcher/ExplorerTypingFrame`、`[Setup]`、`[Mcp]` 等存量键在 load 时按 `DeadSettings` 表清理，也不随同步旅行。

## 4. 命令行参数与常用验证/基准入口

### 4.1 `WinShun.exe` 参数

- 常规：`--background`（托盘静默启动）、`--toggle`、`--query <文字>`、`--settings`、`--quit`。
- 隐藏/内部（`main.cpp` 的 parser 为准）：`--settings-at <place>`（与 `--settings` 同用，转发给已运行实例经 `SettingsCommand.h` 编为 `settings:<place>`）、`--profile <目录>`、`--uninstall-cleanup`（可带 `--show-result`）、`--startup-unelevated`、`--dump <文件>`。`--take-autostart`/`--had-autostart`/`--setup-page` 已随更新器与首次引导删除。

### 4.2 离屏预览与基准命令

所有 `--preview-*` / `--probe-runtime` 均使用临时配置，不触碰用户运行中的 Win顺（退出码通常为 QML 警告数）：

```powershell
# 离屏 UI 预览与生产启动探针
build\release\WinShun.exe --preview-settings build\<task>\settings --dark --scale 1.5 --renderer d3d11
build\release\WinShun.exe --preview-plugins build\<task>\plugins.png --dark --scale 1.5 --dialog
build\release\WinShun.exe --preview-results build\<task>\results --dark --scale 1.5 --renderer d3d11
build\release\WinShun.exe --probe-runtime build\<task>\runtime --with-clipboard

# 按需单元测试（只跑本次改动涉及的套件）
ctest --test-dir build\release --output-on-failure -R '<regex>'

# wsbench 基准与子系统探针
build\release\wsbench.exe                                          # 索引加载与搜索耗时
build\release\wsbench.exe --plugin build\release\plugins\winshun.tools --query "1+1"
build\release\wsbench.exe --extract --sandbox --threads 8          # 文档提取基准

# ASan 与模糊测试（VS 开发者命令行，覆盖 MFT/USN/编码/文档解析）
cmake --preset asan; cmake --build --preset asan; ctest --preset asan
build\asan\wsfuzz.exe -max_total_time=300
```

## 5. 参考性能基线

> 基线条件：i9-14900HX、4 本地盘、MSVC 2022 Release / Qt 6.12、约 316–400 万条索引；普通电脑（50–100 万文件）文件名索引约占 15–30 MB。

| 指标 | 参考基线 | 关键条件 |
|---|---|---|
| 首次全盘建索引 | **~2.6 s**（4 盘并行 MFT） | 含 4.4 GB C 盘 MFT，不含落盘 |
| 启动加载 / 保存快照 | 加载 **~0.15 s** + USN 数十 ms；保存 **~0.26 s** | ~329 万项，快照 ~27 MB，运行中按改动量保存（`core/SaveDue.h`） |
| 文件名搜索 | 常规 **2–7 ms**；单字母 **11–14 ms**；5 万项大列表 **~43 ms** | 400 万项快照，16 线程；已取消路径排序 <0.01 ms |
| 内容搜索 / 内容索引 | 命中索引 **1–10 ms**；直读建索引（开 Defender）**27–34 s** | ~34 万文本 + ~5,800 文档；索引段 75 MB + 文本 17 MB |
| 文档文本提取 | 8 进程 **12–16 s**（5,800+ 份）；PDF 均 ~45 ms | 含副本去重与 `WinShunExtract` 段堆优化 |
| 窗口呼出延迟 | 热启 **~35 ms**；首次 **~60 ms** | 启动阶段预渲染 |
| 内存占用 | 条目元数据 **25 B/项**；329 万项索引 ~110 MB；GUI 常驻 **~120–140 MB** | `FileIconProvider` 像素预算 8 MiB |
