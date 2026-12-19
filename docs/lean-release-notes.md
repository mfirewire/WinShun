## 未发版（审计 A 修复 + 隐私/空内容/RTF 轮）

- A1：设置页截图/代理文案与截图翻译提示改走“添加插件”口径，代理说明改实际联网面（模型下载、站点图标、搜索建议、链接标题抓取）；wording gate 扩到 SettingsWindow.qml 与 CaptureOcr.cpp 禁“去插件库/插件库里”。
- A2：使用说明与 features.en 插件口径纠正——kill 移入不随包、局域网传输与压缩包搜索移入随包默认启用，压缩包/发送到段落同步随包口径。
- A3：本地装回 cloudbackup 后云同步恢复（enabled 且 webdavUrl/githubRepo 非空即为同步去处，上游 throughCloud 语义；判定抽 cloudSyncThrough 纯函数，tst_settings 七断言定死）。明示：后填云地址可能立即提示插件不支持同步（上游既有时序，未改 configure），设备验收含此序。
- A4：runner 删 switches 进程内死分支（switchesEntry/QtLane/known 及 exe/appDir 参数、WS_APP_DIR 提取），进程内只剩 tools；宿主本就不发 switches，本地装回照旧按普通程序跑。
- A5：CommandLine 瘦身为旧 ws PATH 清理（删 add/analyse/probe/toVariant/wsExe 与 Sources/Status 等死面，保留 removeFromUserPath 闭包；withEntry/entryOf 明示为测试面）；scoop::shimsFolder 仅 analyse 用，随之整删（明示选择：整删，不记录保留）。
- A6：sync 明示 build-only 不进包——CMake/build.ps1/架构与插件文档、sync package README 与 main.cpp 注释统一「选项仅本地构建，ON 只产 WinShunSync.exe，须与 package/plugin.json 组文件夹再添加插件」；Package 步加负断言（包内无 WinShunSync.exe、无 plugins/winshun.sync）。
- A7：`notifications` 权限双排除——`install::unconfirmed` 与 `Updates::widening`（names+flags）均排除、`confirmedFor` 先过滤再空判（仅 notifications 落 {"none"}），新版本多要它不再触发重新同意（首次启用确认照常）；plugins 文档 toast 段/文件夹菜单/权限表/widening 段改已移除口径；tst_legacyresidue 新增 notificationsNeverWidens 断言。
- A8：pitfalls 两篇清除已删机制（installer 篇删 transientHold/blockedOnThisComputer/HeldFile、PrepareToInstall/RemoveRunAsAdmin、verify-installed-upgrade、Scoop update/卸载钩子、RemoveServiceFolder，RUNASADMIN 只留 shell 半条；plugins 篇改「插件与本地装回」、inProcess 改 tools-only、MCP/ws 节标上游维护参考、break/explorer-tabs/ocr-search/gestures 标本地装回维护参考、IsoTime 路径修正）与收藏文档（删 `+` 按钮句、分组口径、排顺序只留拖动、删导出句）同步。
- P1（隐私/空内容轮）：剪贴板隐私标记不再拦记录——`ExcludeClipboardContentFromMonitorProcessing`、`Clipboard Viewer Ignore`、`CanIncludeInClipboardHistory == 0`、`CanUploadToCloudClipboard == 0` 的复制（无痕浏览等）照常记录，标记只进诊断格式表。**中间态：『不记录这些程序』名单仍在（名单内程序仍不记录），本批不可单独发版**，与 P2 成对。带标记内容明文入本机历史 SQLite、可搜索、进备份；敏感内容自动遮罩默认关。普通粘贴仍进 Win+V；masked（已遮住）条目粘贴时写三标记 0，不进 Win+V/云剪贴板/剪贴板监控；纯文本粘贴（pastePlainNow）传播来源复制的标记（来源没带标记的密码仍会进 Win+V）。诊断包的剪贴板元数据（来源程序文件名、格式 ID/已知格式名、Unicode 文本字节数与 UTF-16 长度即密码长度、序列号、读取结果，不含正文）对带标记内容同样采集，诊断包只在主动导出时离开本机。sync 插件不随包；本地装回 sync 的机器上，密码管理器内容仍不同步（跨设备外发过滤保留），本机历史照记。live 测试隔离改用本机 own mark（id 0）+三标记，清理留哨兵不裸清空；docs/validation 下历史 harness 的隔离口径已失效，今后 live 测试须带 own mark。回退须与 P2 成对逆序，已记录的带标记条目不会被回退清除。
- P2（隐私/空内容轮）：『不记录这些程序复制的内容』名单整块删除（设置行、AiSettings 目录、watcher 判定全删；旧 ini 的 `Clipboard/ExcludedApps` 键首次 load 清理、且不跨机同步传播）。至此 P1+P2 原子对完成，P1 条的中间态句（标记不拦、名单仍在）被本条取代：**密码管理器、无痕浏览复制的密码也会进历史，明文、可搜索、进备份；敏感内容遮罩默认关**。无按程序逃生口，不想记时托盘暂停记录或关记录开关；原名单的 ArcMap workaround 随功能消失。设置搜「密码/无痕」落到记录行。回退须逆序成对（先 P2 后 P1）；旧键已被清理的机器自定义名单不可恢复，已记录的密码条目不清除。
- 记录接受（不修）：P3-7 主题死分支、`scoop::updateCommand`、manifest `ai`/`aiExpose` 字段与命名残留，维持现状。
- 记录待裁决（未改）：ISSUE_TEMPLATE 引流上游的措辞，待用户裁决，不与上行接受合并。

## 发版摘要（0.87.0-lean-20261218）

- 性能移植（上游 v0.98.0）：AVX2/SSE2 搜索加速与 SearchAccel、前缀缓存、正则预过滤；索引冷热分层（3.14M 条目上游实测私有内存约 −16 MB）与 ResultModel 角色 diff；240Hz 剪贴板/启动器滚动与缩略图管线；设置页搜索批处理、applySettings diff-gate、D3D11 idle trim。tst_core/tst_capture 入 CI gate（14）。
- 上游修复与功能（A–C）：#732 Markdown 表格线缩放、#765 表格 OCR 近格、#768 剪贴板占用等待；截图 hover 选框平滑整链（#761+1bc+5f6，默认 normal 开启，可关）；Markdown 预览虚拟化分块（上限 1M 字，B8.3 图片守卫保留，#755 未引入）。
- epub+压缩包预览：内容搜索可读 epub（默认开进内容搜索，索引每本约增 0.3–1.2 MB 估计）；空格/Alt+P/搜索/剪贴板预览压缩包成员树（#739，只列不解压，列举成功优先于系统 handler，无专用开关）。archive 插件 1.0.4、capture 插件 1.1.78（均为 lean 本地递增）。
- F1：修 tst_clipremote CI flake（用例间清剪贴板隔离+失败 dump）。
- 明示：未签名（SmartScreen 可能提示，用 SHA256SUMS 核对）；随包四插件默认启用为官方权限出厂预授权（capture elevated、localsend network:listen、networks private、capture 热键手动录制）；远程 OCR/模型按需下载（来源与 hash pin 见 README）；便携包覆盖解压升级，不冲已有 `data/`。已知限制：管理员提权运行时，per-user 注册的预览 handler（如本机 .pdf）激活失败、PDF 等只显文字，临时不提权可恢复（上游 PreviewHelper 修复未移植）。

### 本轮明细（性能移植+上游引入+epub/压缩包）

- P1：移植上游 6da8ff9f——240Hz 滚动/角色缓存/缩略图管线（ClipModel when() Win32 本地时间+today/yesterday 缓存、fastFileName 零 QFileInfo、GetFileAttributesExW 探针缓存、fastEscapeHtml、per-id 角色缓存 4096 上限 masked 旁路；缩略图 worker 线程 D3D11 归一+并发去重；QML delegate sourceSize 不变、ShownRows O(1) 增量去 childrenRect、ClipActions sticky、RowActionsPool 预尺寸、PlainText 快路、Gallery reuseItems、ScrollPixelAlignment 显式 dpr/bottomUp）。lean 剥离：ClipActions rowButtons 6 处删（按钮恒显）、ResultRow presentation/structured/wordTitle 三分支剥离只留 renderedText+PlainText 快路、PluginNotesDialog modify/delete 丢弃、tst_clipselect 只取 whenFormattingAndRowCacheInvalidation（batchFilter 属 18db 留 P2b）；tst_clipimage 入 CI 构建目标 build-only 不入 gate（计数 12 不变）。
- P2c0：tst_core（约 339 用例）基线入 CI gate（构建目标+gate 正则+flake 复跑清单，计数 12→13），为 P2a 搜索移植先立可归因基线；此前 tst_core 从未在 CI 跑过。
- P2a：移植上游 e2330f08 搜索加速——AVX2/SSE2 运行时分发文本折叠搜索（intrinsic 只在 4 个 noinline Avx2 函数，CI 加 dumpbin 断言步查 TextUtil.obj 的 ymm 只在 Avx2 函数内、SSE2 回退无 ymm，保留为常设断言）、SearchAccel 懒建只读索引、前缀缓存收窄、正则预过滤、拼音位掩码与 fuzzy::matchScore；核心文件整取 e233 版（NameSearch.h 随本批落 18db 版含 warmSearchAccel 声明，预热钩子留 P2b），伴随头全随本批（SearchEngine/Crawler/UnderFolder/FolderSize/SearchTypes/ContentIndexer/MarkPlace 新增），ContentIndexer.cpp 最小回贴 documentProcessLimit（clamp(hw/4,2,8)，与 lean documentProcesses 同值、内存门版留 P2b），Crawler 回贴 OwnFolders::holds、FolderSizes 回贴 estimateText、Shell.h 只加 cannotStartOpener 声明（定义随 P2b Shell.cpp）；剥离：Favorites/SystemCatalog 整套不取、promoteFavorites 两处回贴 base 语义（isWeb||isPlugin 排除+indexOfFavorite、删网页收藏去重块）、moc 尾 include 删、CMake 只加 SearchAccel.h 一行、MCP 流式 JSON（IsoTime/McpTools/tst_mcp）不取；App.cpp IdleTrim keep lambda 首行加 trimCaches 钩子；tst_core 加 simdTextPinyinMasksAndFuzzyScore、searchAccelPrefixCacheAndMutations 两函数入 gate（计数 13 不变）。顺带激活的漂移（exactSuffix 顺序、bySize 文件夹大小估计、placeWindows ahead、fuzzy 标记补齐、typed 路径分词）与惰性项（OwnFolders 链恒空、countWalk 等）按附录验收；明示残余：有 AVX2 的机器上 SSE2 回退路径无人覆盖。
- P2b：移植上游 18db8c2e 内存分层与角色 diff——ResultModel assign 区分已变行与仅高亮变化行（未变行只发 NameHtml/NameMatches/FolderMatches 三角色，不再触发全部 delegate 绑定；高亮词/pinyin matcher 每 assign 预编译、逐行匹配区间 memoize；Win32 本地 yyyy-MM-dd HH:mm 快格式化+1s cachedNow+modifiedText 懒 ShortFormat）、Elide 纯数据 8 槽 per-font 字形 advance MRU 缓存（ASCII 数组+512 槽 BMP 表，无静态 QFont/QFontMetricsF、无 TLS；栈上前缀缓冲、highlighted 单遍转义）、FileIndex 冷热分层（热 EntryScan+name chunk 优先驻留私有预算，冷 EntryLinks/时间戳超预算/4 溢出映射文件，SearchAccel 在大索引/小内存上保持启用；上游 3.14M 条目实测加载私有内存 134.9→118.7MB、活跃搜索 167–172→151–154MB，延迟/parity 不变）、SearchAccel 单飞预热（warmSearchAccel+accelBuildMutex，App finishOpeningWarmup 两分支在 HotPages learn 后同 longReadLock 内预建，shouldWarmAccel 不等 IdleTrim、每次开启动器未建即异步预建、已建零成本）、ClipModel setRows 连续行删除/插入合并为区间信号（O(N²)→O(N)）、Shell canRunAsAdministrator 零分配后缀判定、ContentIndexer 内存门激活（内存占用 ≥70% 且可用 <4GiB 时文档抽取降 1 路；plan 改 scan/fileName 避冷列、unread 检查随入但恒空惰性）。整取 18db 终版：NameSearch.cpp/FileIndex.cpp/.h/ResultModel.cpp/.h/Elide.cpp/.h/Shell.cpp/ContentIndexer.cpp（NameSearch.h 已随 P2a 落 18db 版）；lean 剥离：ResultModel isWebAddress 网页收藏分支、kEmptyRecycleBinCommand 分支、comesWithSwitches 回贴 isPowerCommand、回贴删 kGuideCommand 分支、moc 尾 include 删、Favorites.h 无用删 include；Shell emptyRecycleBin 函数剥离（无调用方、不留死代码）；ClipModel 只贴 setRows 批合并（与 P1 m_rowCache/m_fileProbes clear 不冲突）；PreviewInteractionProbe lean 路径贴纯增检查块（ResultModel diff/时间格式 parity/Elide 缓存/canRunAsAdministrator，进 tst_previewinteractions gate）。tst_core 加 hotColdStorageTieringAndWarmSearchAccel、tst_clipselect 加 batchFilterRemovalsAndInsertions（计数 13 不变）。顺带激活的漂移（ResultModel 高亮 placeToMark 最长词优先、bySize 文件夹大小 ≈ 估计显示、Shell cannotStartOpener/openAndSelect #689 定位不双开、ContentIndexer 内存门）与惰性项（Tray/PartOfSpeech/Presentation 角色、widestText/highlightedHtml/setSizesKept、OwnFolders 链恒空）按附录验收；tst_elide 不在 gate，Elide 靠探针+设备视觉核对。
- P3a：移植上游 a59c9209 的 SettingsSearch 批处理——setQuery 期间各行 report() 只置脏标志，revision/active 信号发完后统一 recount 一次（countsChanged 每查询至多发一次，消除逐行 O(N²) 级联）；行销毁触发的 recount 改排队合并（scheduleRecount，QueuedConnection 去重）；高亮色 hex 名缓存 m_colorName、match 结果列表 reserve。SettingsSearch.cpp/.h 直取 a59 hunk（lean 与上游父版仅差 moc 尾 include，已剥离保持）。探针覆盖计数端到端，不验 countsChanged≤1（明示）。
- P3b：移植上游 a59c9209 的 applySettings diff-gate（lean 化）——与上次已应用 Settings 快照逐组 tie 比较（118 字段），改一项只重跑相关子系统：proxy/language/全局热键/按键监听/外观/剪贴板核心/任务栏/插件（含截图与 PrintScreen）/dropPie/托盘/userApps/shellmenu/pluginUpdates/backup/sync/启动器单项/contentOptions/fileTypes/quickFilters/索引（30 字段）分组门控，initial 恒全量、末尾无条件更新快照与插件宿主标志。lean 化：上游 136 字段删已删功能 25 个（MCP 8、任务栏搜索框 3、UI 风格/玻璃 3、Arke 2、输入/预览新字段 4、单项 5），mcpChanged 余 9 字段正是 pluginToolsPolicy 输入、改名 toolsPolicyChanged 并入 pluginsChanged 不丢弃，tellLauncherFolders tie 由上游 2 字段扩为 7（补 folderHintDismissed/excludedPaths/excludedNames/everythingCompat/selectedDrives，修 everythingCompat 开关后排除口径不即时更新的真漏跑），hostChanged 照上游保留（lean 恒 false，防宿主改懒创建）。恒跑不门控：everythingCompat 自守卫块、applyFolderMenu、applyDialogs、filemanager 两行、启动器/剪贴板/预览廉价 setter 批量段（含 keepPinned exchange、clipKeysChanged 等自带守卫）。自动化覆盖为零（tst_settings 不链接 App.cpp），靠逐组设备验收（明示）。
- P3c：移植上游 a59c9209 的设置窗 D3D11 idle trim——showSettingsNow 创建路径 attachIdleGraphics(window, 3s)（隐藏 3 秒后归还 D3D11 staging/command buffers、重开即时；只在创建分支 attach 一次，窗口卸载重建时随新窗口再 attach），giveMemoryBack 增加 trimD3d11Device(m_settingsWindow) 与启动器/剪贴板窗并列。a59 的 SettingsWindow.qml hunk 不取。明示与 lean 已有 settingsPagesWentAway 关窗 1 秒 releaseGraphics 重叠，增量收益可能近零（方案可选裁决项，默认做）。
- RW1：审计返工（A 面 P2-1）——P3b index tie 补 6 字段（everythingCompat/networkExcludedNames/networkExcludedFiles/networkVerifyHours/networkVerifyHoursUnwatched/networkThreads），index 组 24→30 字段、tie 唯一字段 113→118（everythingCompat 已在 tellLauncherFolders tie 计过，净增 5）；此前单独改这些设置不启动 m_indexOptionsApply，indexOptions 经 crawlRules/hiddenRules/shareOptions 读到的排除语义与网络 share options 陈旧到下次 tie 内字段变化或重启。
- A1：移植上游 e0e47c3f（#732）——Markdown 预览与插件使用说明的表格线在 150%/175% 缩放下粗细均匀、交叉处不发深，窗口跨不同缩放屏移动后按新 ruleWidth 重排（TableRules 整像素线宽、ReadingStyle pageColor/lineWidth、PreviewBody ruleWidth/restyle/onRuleWidthChanged 与 B8.3 guarded MarkdownDocument 共存）；PluginNotesDialog modify/delete 保持删除、其 +2 行丢弃。tst_markdownpreview 并集（lean 五函数含 B8.3 guard 全保留 + 上游 tableLinesAreEven 像素测试与 QT_SCALE_FACTOR=1.5/D3D11 新 main，theDocumentIsStyled 补 Qt::white,1 两参），CI 口径改真平台+D3D11（去 offscreen、QSG_RHI_BACKEND=d3d11、清 QT_QUICK_BACKEND、QT_PLUGIN_PATH prepend），build.yml 失败诊断重跑段 env 同步（含 else 与段尾清理防泄漏到 tst_core/probe 重跑）；gate 计数 13 不变。
- A2：移植上游 f38ca9fb（#765）——表格 OCR 相邻窄格不再并格、裁剪带边距的横线不丢（OcrTable.cpp 两处判据，零新依赖）；tst_ocr 入 CI 构建目标 build-only 不入 gate（新测试尾段要真实模型+YaHei 字体，CI 只保编译不跑 tableSplitsNarrowAdjacentCells，运行验证靠设备验收，明示残余），gate 计数 13 不变。
- A3：移植上游 437e4f5d（#768）——剪贴板被远控/其他程序短暂占用时写入等待而非直接失败（watcher 工作线程同步等最长 1.2s、粘贴投递等锁 300→1000ms、贴图同等待；无竞争零新增延迟，极端占用下历史捕获迟到约 1s 级不卡 UI），超时诊断导出含 recent_writes/clipboard-write-failed 的 blocker pid+exe 基名（无内容无完整路径）；Clipboard.cpp include 区 Http.h 与 Foreground.h 两行都留，gestures-plugin/Engine.cpp modify/delete 保持删除整段丢弃（grep 确认目录不存在）。新测试在 tst_pinclipboard（WINSHUN_PLUGIN_SYNC 门控、lean OFF 不编译不入 gate，时序敏感），gate 外 sync-ON 一次验证见执行记录，gate 计数 13 不变。
- B0：tst_capture（4445 行）基线入 CI gate（构建目标+gate 正则+计数断言 13→14+失败诊断重跑清单，仿 P2c0 先例），为 B1 hover 状态机测试先立可归因基线；A 批未触其 CaptureSession/AnnotationModel/wscapture 链接闭包，基线归因成立。
- B1：移植上游 23d57bcd（#761）——截图框选前 hover 选框平滑过渡+元素间隙防闪（HoverMotion、shownHover/hoverLabelRect、overlay FrameAnimation），设置 Capture/HoverAnimation 四档 off/fast/normal/slow、**默认 normal（默认开启的行为变化）**，选 off 关、系统动画关自动停用；逻辑拾取不变、只平滑视觉框。capture_ru.ts modify/delete 保持删除，docs/features.en 与使用说明只手工移植 hover 句到 lean 口径，capture_en.ts 新串 7 条译文非空无 unfinished；gate 14 不变。本批为节奏中间态，不发版（B3 定版）。
- B2：移植上游 1bc037b3——hover 速度门控 transit gating 与落点预测（HoverMotion/CaptureSession+tst_capture）。根 README 内容冲突保留 lean 版、docs/release-notes/v0.98.1.md modify/delete 保持删除、plugin.json 不取上游 1.1.91（版本仍 1.1.77、权限恰 7 项无 notifications，正向断言过），版本号 B3 统一 lean 本地递增。已知缺陷明示：本枚 scale 方向错误（dpr=1.5 速度高估 2.25 倍）+弹簧偏慢，B3 修复；**本批落地后禁止发版/禁止设备验收下结论**，只验 CI 绿；gate 14 不变。
- B3：移植上游 5f6a6625——hover 节奏定版（scale 改乘法修 B2 高估、hold 重构 cruise/transit/容器、刹车落点、弹簧分档；**默认开启**，Normal cruise hold 260 ms 量级快扫视觉框滞后，选 off 关）。capture 插件版本 1.1.77→**1.1.78（lean 本地递增、非上游 1.1.78 内容，防未来挑 capture 提交时误判）**，权限集与现版 7 项逐项不变、无 notifications（plugin.json 与随包 zip 内同断言，见执行记录）；插件 README 中英双加 1.1.78 条目（涵盖 hover 与 A2 表格 OCR 近格、A3 贴图剪贴板等待），顺手修 README 权限段中英仍列 notifications 与 plugin.json 不符的存量错误。A 批改了 capture 二进制而版本本批才递增，靠终版前不发版保证不出现同号异内容发布；gate 14 不变。
- C1：Markdown 虚拟化分块核心（上游 b5840b90 子集手工移植，不切 UI）——MarkdownPreview 新增 prepare()/styleBlock/resizeBlockImages 与分块启发式（Rich/Code/Image/Rule、表格 32 数据行重复表头、列表 10 行/700 字、引用 12 行/800 字、代码 40 行切片、引用式链接定义回填、plain 文本生成），B8.3 guard 全套织入：保留 lean 强化版 withoutRemoteImages、localImageAllowed、GuardedDocument 与 MarkdownDocument，不取上游弱版正则、isRemoteSrc 整删；probeLocalImageSize/collectInlineImageSizes 入口先 localImageAllowed，不通过不打开不缓存尺寸、resolvedOut 清空，独立图不通过/无尺寸走 alt 文本 Rich 块；applyBlockStyle 的 imageSizes=nullptr 分支与 resizeBlockImages 恢复 localImageAllowed 前置判定，遗留 style() 保留（e0 像素测试继续走它）。不改 PreviewBody/FilePreview 渲染路径、kMostChars 保持 200'000，新 API 暂无 UI 调用方（测试调用），旧路径行为不变、可独立回退。tst_markdownpreview 三方并集（lean 五函数+A1 像素函数保留，上游 stripsRemoteImages/splitsBlocksAndPreservesSemantics/virtualizesLargeMarkdownFast 加入，后者 prepareMs<400 计时硬断言首跑观察 runner 抖动）+ 新增 prepareKeepsOutsidePicturesOut guard 样本（独立图 ../、盘符、UNC 正/反斜杠与编码、junction 出文件夹、Rich 内联同组拼写，断言不产生 Image 块且 imageSizes 为空）；丢弃 b584 的 tests/CMakeLists.txt hunk，ArchiveRows.h/Unc.h 等父链符号 grep 零命中；gate 14 不变。（C1 首推 gate tst_markdownpreview 三连红、诊断重跑同 exe 59/59 三连绿，gate 红因定位为 virtualizesLargeMarkdownFast 的 visibleGuiMs 计时断言（gate 235 ms vs 诊断重跑 5 ms，冷字体/排版缓存），加一趟不计时预热后保留 150 ms 断言；诊断段加 gate 输出文件转储与同条件重跑，见 C1 修复提交。）
- C2：Markdown ListView 切换（b5840b90 子集手工移植）——FilePreview worker 上 prepare()、跨块拖选 setMarkdownSelection，暴露面 markdownBlockCount property + 六 accessor + styleMarkdownBlock/resizeMarkdownBlockImages 两 Q_INVOKABLE 与 QML body.preview.* 绑定逐一对账（9 Q_INVOKABLE+1 property）；PreviewBody 单 TextEdit 改 ListView 虚拟化（reuseItems、cacheBuffer 480、ListWheelScroll logicalPixelSteps），Rich delegate 走 MarkdownDocument guarded install()+setContent、禁止 text:/baseUrl: 直赋，delegate 复用换块显式 restyle、不 detach 析构中 TextEdit，独立 Image 块只绑 C1 已判定通过的 resolved URL；kMostChars 200'000→1'000'000（与 kTextBytes 1 MiB 对齐），200k–1M 字 .md 从只显示源码变为可排版。**剥离 #755 两侧**：不引入 selectAll/allText/allSelected/markTextInteracted/setPointerInText、selectAllRequested 信号与相关状态，QML onSelectAllRequested/selectAllMode 一并删除，grep selectAllMode|onSelectAllRequested|markTextInteracted|setPointerInText|allTextPicked 零命中；lean 渲染态 Ctrl+A 本无此功能、不构成回退，#755 独立决策另轮。probe 适配：previewMarkdownText 现为 MouseArea，改模拟跨块拖选断言（不靠 #755），并加文件夹外内联图不加载断言补 Rich delegate 级 guard CI 样本。TOCTOU 明记：独立 Image 块为 probe 时判定、QML 异步加载时不复判，junction 在 probe 与加载之间换指向的窗口比现状（loadResource 加载时判定）宽，按默认决策接受 probe 时判定。gate 14 不变。
- RW-A1：审计 A 面 P2-1 返工——hover publish() 默认改非 immediate，只有方案明示的 Tab（windows-only 切换）与滚轮层级步进显式 publish(true) 立即发布；UIA 答复 refreshHover、setFlyout、mouseLeft、间隙按下等 incidental publish 一律走防闪 hold，快扫时整窗不再被异步答复冲闪（逻辑拾取不变，按下释放仍选逻辑 hover）；tst_capture 新增 hoverIncidentalPublishKeepsHold 覆盖同 pick 不 flush、容器扩张不直 commit 且 hold 落点、press 保 hold、Tab flush；gate 14 不变。
- RW-A2：审计 A 面 P2-2 返工——Markdown 段落/引用分块加硬上限（段落 16 行/1200 字、引用沿用 12 行/800 字但不再只在空引用行切分），无空行大文档与单行长段落/长引用不再成为单个 Rich 块全量排版（1M 上限暴露面关闭）；超长单行优先在空格处切片、续片引用行补 `> ` 前缀，续块上下间距为 0 与前块贴合，跨切分点的行内标记按字面显示（与列表分块同类启发式取舍）；tst_markdownpreview 新增 paragraphAndQuoteChunksAreBounded 样本断言块数与单块上限；gate 14 不变。
- RW-A3：审计 A 面 P2-3 返工——Markdown 图片显示高度封顶 1600 逻辑像素（独立图 hint/自然宽高比在 prepare 按比例缩放、QML delegate 再封一层且解码宽按宽高比封顶使解码高有界，内联图 applyBlockStyle/resizeBlockImages 同封），`width="1" height="100000"` 或 100×100000 极端宽高比真图不再撑出十万级 delegate 破坏 ListView contentHeight/滚动定位，极端图改为收窄显示；tst_markdownpreview 新增 imageShownHeightIsCapped 样本（恶意 hint、仅 height hint、自然极端图、内联 style/resize 两路、普通图不变）；gate 14 不变。
- E1：移植上游 2c6f0c96——内容搜索能读 epub 电子书（container.xml→OPF spine→既有 HTML 读取器，书名/作者在前；epub 入文档扩展名表 28→29，索引/搜索/预览/大小分档自动覆盖；零新依赖，沙箱 Extract 解析，权限不变；winshun_ru.ts modify/delete 保持删除，使用说明不带「底下写着为什么」半句，架构 §6 不支持清单 EPUB 换 mobi/azw3、压缩包半句留 D3 改）。**默认开、无 epub 单独开关**：「搜索文档」默认开时 ≤50 MB 的 epub 自动进内容搜索，关「搜索文档」同时关 docx/pdf 全文搜索，调低文档大小上限可排除大 epub。已开内容索引者升级首轮全量现读全部 epub（NAS/共享上已索引的同样被读），索引每本约增 0.3–1.2 MB（估计）；未开内容索引者每次内容搜索现读现抽，代价在搜索耗时。预览无 epub handler 时显示书名/作者/正文纯文本（上限 64 MB，与搜索 50 MB 不一致），有 handler 仍走 handler；固定版式/漫画 epub 抽不到字、命中无章节位置。tst_core 已在 gate（extractEpub+docExtractorSandbox 真 epub 自动进 gate），gate 14 不变。
- D3：移植上游 e731ad98（#739 part2）——压缩包预览 UI：zip/7z/rar/tar.gz/tar.xz/tgz/cab/iso 及 jar/apk 预览显示成员树（文件夹可展开/收起、每行大小、内容加密带锁），空格、Alt+P、搜索面板、剪贴板文件预览四入口共用；docx/epub 不被截胡，云端文件跳过。**列举成功优先于系统 handler**（失败落回 handler/文档/Facts），**无专用开关**（空格预览可整体关；有 QuickLook/Seer 时空格/Alt+P 归它们，无时 Alt+P 内置预览且无退出；面板/剪贴板恒内置无退出）。格式口径：预览含 jar/apk，archive 插件默认不含（插件卡片「还要收录的类型」可加）。只列不解压，3 s/200k 成员/5000 行截断明说；tar.bz2、tar.zst 不支持（只显信息卡）。archive 插件 1.0.3→**1.0.4（lean 本地递增；与上游 e731 时点 1.0.4 重号、内容不同，上游后升 1.0.5，防误判）**，权限两项（winshun:search+files:read）不变。文档处置：使用说明修复设计稿孤儿句、删「不预览的文件类型」设置句（lean 无此设置，QuickLook/Seer 半句保留顺句法）、validation/archive-preview 整删不入仓、pitfalls 修复字面控制字符后取、README 中英预览行补压缩包一句、架构 §6 改终版口径（宿主只列成员不解压正文）。窗口测试 tst_archivepreviewwindow[_scaled] 只注册不入 gate（运行覆盖零靠设备验收），子集名单加 treeKeepsEveryTopFolderWhenCutting、Totals 断言 20→21，gate 14 不变。
- F1：修 CI flake（tst_clipremote 约 1/3 红）——根因是新建 ClipboardWatcher 把上一用例残留剪贴板内容当初始捕获记一笔，aWordCopy 用例启动 fake WINWORD.EXE 的延迟给了它落地时间窗、计数错位一位。每用例 init/cleanup 前后清空剪贴板隔离（全套覆盖），新增初始捕获产品行为用例 aCopyAlreadyThereIsRecorded（预置剪贴板→构造 watcher→断言只记一笔，Totals 13→14）；workflow 失败 dump 补 LastTest.log 的 tst_clipremote 段（同 markdownpreview 做法），以后红必有断言行。验证口径：绿一次不证明消除，后续 10 个 run 无 clipremote rerun 才关闭。gate 14 不变。
- RW1：审计 A 面 P2 返工——ArchiveTree 建树加节点硬上限 300,000（成员上限 200k 不封隐含文件夹：唯一顶层+30 段深链的构造包在列举上限内可膨胀为 640 万节点、在宿主进程分配 GB 级内存）；超限成员只计数不建节点，files/folders/bytes/locked/hidden 照常精确累计（隐含文件夹按路径哈希去重计数、已建文件夹的 size/items 含超限后代），呈现沿用 5000 行截断语义（末行「还有 N 项」含未建节点、顶上 hidden 注记照常）；tst_archivepreview 新增构造形状用例 treeCapsNodesButCountsAll 进 CI 子集名单，Totals 断言 21→22，gate 14 不变。
- RW2：审计 C 面 P2+P3 便宜项返工——使用说明压缩包退出路径收窄（面板/剪贴板恒内置无退出，QuickLook/Seer 只管空格/Alt+P，与 notes 同口径）、epub 预览句条件化（有 handler 走 handler、没有才显示书名/作者/正文）；ArchivePreviewProbe.h 注释删 --russian/--style tactile 残留；features.en 压缩包口径收窄为 tar/tar.gz/tar.xz（tar.bz2、tar.zst 不列举）。纯文档/注释，gate 14 不变。

## 发版摘要（0.87.0-lean-20261217）

- CP1：移植上游 4778db4（#729）——Word 小表格无图时除 RTF 外再存 HTML，从历史粘到 PowerPoint 成表格；HTML 被延迟渲染拒绝时走 askAgain 重试（带 refused），不静默降级。其余剪贴板失败场景（虚拟文件等）先记着不做。
- 明示：未签名（SmartScreen 可能提示，用 SHA256SUMS 核对）；随包四插件默认启用为官方权限出厂预授权（capture elevated、localsend network:listen、networks private、capture 热键手动录制）；远程 OCR/模型按需下载（来源与 hash pin 见 README）；便携包覆盖解压升级，不冲已有 `data/`。

## 发版摘要（0.87.0-lean-20261216）

- 本版为第三方审计（a3335c05，NOT READY）后的修复轮：B1–B10 全批 + 第⑥步审计返工 RW.1–RW.9，审计复核 READY，设备验收通过。
- B1 P1 修复与 CI 测试门；B2 随包配置脱敏（空 `data/`、四插件默认启用、直达主界面）；B3 安装器整删；B4 死模块删/瘦身；B5 设置面归位与收藏管理最小恢复（改名/关键词/分组/圆盘开关，RW.8 加删除按钮）；B6 失败 pending 通知队列；B7 存量残留与安全删除；B8 #711/#694 整移植、Markdown 同文件夹图片守卫、单列空表；B9 Qt 哈希 pin、许可证、单层 zip+SHA256SUMS、删 bucket/CNB、README 口径；B10 P3 收尾。
- 明示：未签名（SmartScreen 可能提示，用 SHA256SUMS 核对）；随包四插件默认启用为官方权限出厂预授权（capture elevated、localsend network:listen、networks private、capture 热键手动录制）；远程 OCR/模型按需下载（来源与 hash pin 见 README）；便携包覆盖解压升级，不冲已有 `data/`。

## 修复轮次（2026-12-16 起，lean-fix-20261216）

- RW（第⑥步审计返工）：非提权收藏圆盘的失败通知接回 pending 队列（与 helper 路径同键 `drop-pie:`）；web 插件不在场时其关键词不再占用收藏/截图关键词校验；影子副本删除确认时复核仍被遮蔽；收藏编辑保存按路径校验身份、分组已删时报错；使用说明删 Scoop 节改便携口径，plugins.md/en、features.en、capture 插件 README 英文段清现行口径（AI/MCP/ws、插件库、switches 随包、四风格）；CI 测试门加计数断言、wording 断言覆盖使用说明/features.en/plugins 中英与插件 README 英文禁用词及空 lambda 模式，版本/许可证断言补齐；`WINSHUN_LEAN_DATE` 去 CACHE；审计 C 六项全清：AiSettings 目录表只留搜索字段（成员指针防漂移保留）、ToolHost cli/encode/token 死面与 `mcp` 临时路径删、glass 死字段全链删（存量键入 DeadSettings）、文档陈旧与孤儿截图清、tst_settingssearch 中英探针入 CI 门（计数 12）。收藏管理项目行加「删除」按钮（确认框显示收藏名，取消不删；后端只恢复最小 remove，探针覆盖取消与落盘两路）。审计 A 的 P3-3/4/5 接受不修：Markdown 预览超长 base 路径退回拼写判定（>~1000 字符目录 + 预置 junction 才触发）、`PluginConfig.extra` 不保空组/空 Hotkey（无语义空值）、capture notice watcher 事件可被重入标志吞（下次打开启动器时兜底导入）。

- B10：P3 收尾——死设置键 load 清理补齐（`DonateOnGleaningPage`/`ExplorerTypingFrame` 入 DeadSettings 表，`Update/*`/`UiStyle` B7.4 已关；插件 `Ai=` 只读不写）；死状态整删（toast/notice/AI applying、`screenWithMouse`、`SettingsEditor::openUrl`、AiSettings Env/State/check/after 执行面、ToolHost external 面、PluginUpdates 孤儿成员；AiSettings 目录表保留给设置搜索/深链，标题翻译上下文保留）；同步文案去掉云备份/插件库指称；探针与 tst_traymenu 收敛 fluent 单风格（glass-controls 探针整删，glass 设置字段保留未动），#548 长列表滚动跟随检查恢复（选中+reveal+列表滚动，设备探针）；switches `package/` 两文件与 `third_party/zstd` 闲置目录删除，CMake/skills 口径修正，`winshun.go` 示例保留（不随包、测试 fixture），`Qt6OpenGL.dll` 保留（Qt6Quick 硬导入，导入表核实）；updater 尾巴复核：prepare 不再写 `Updated*`、清存量 `Updated*`/`Dismissed`；F-18：`build.ps1 -Tests` 真构建测试（`--no-tests=error`）、设置搜索探针表对齐（aiPage/插件库/API 密钥行删、消息记录 tab 1）、CommandLine PATH 文本最小用例入 tst_legacyresidue（tst_appearance 不存在，fluent 外观覆盖在 tst_traymenu、非 CI 门禁；tst_pluginupdates 不存在，prepare 覆盖在 tst_legacyresidue）；架构文档现行化（design-cli/design-gestures 删除、copyOfCapture 段、onboarding 引用、隐藏参数表按 main.cpp 核实）、截图页删四风格与已删插件图、剪贴板/Markdown 上游同病边界逐项标注接受；i18n lupdate 总清理（winshun 4113 条、capture 1114 条，0 obsolete，123 条新字符串补英文）。
- B9：构建/发布面——CI 的 Qt 下载改写死 allowlist（版本 6.12.1-0-202611180427、四 archive 的大小与 SHA-256 入仓，URL 直接拼，不再读 Updates.xml，服务器改不了版本也加不了 archive；hash 经 CI 两次下载一致、并与 Qt 随 archive 发布的 .sha1 sidecar 逐个交叉核对，Updates.xml 的 <SHA1> 是包级值不是单 archive hash）；actions pin commit SHA、runner pin windows-2022（缓存键随 runner 走；pin 后暴露 tst_capturesettings 的 QSettings 缓存竞态，已修）。产物补 LICENSE.txt（MIT）与 licenses/qt/（LGPL-3.0/GPL-3.0 文本+Qt 声明；官方 Qt binary archive 内没有 LICENSES/ 与第三方 notices，已核对，文本为仓内 vendored 的规范文本），onnxruntime 许可证注明 dll 为运行时下载。CI 直接产出单层 `WinShun-<版本>-lean-<日期>.zip`（日期单一来源 CMakeLists 的 WINSHUN_LEAN_DATE，发版 bump 该行）与并列的 SHA256SUMS.txt（含 zip 本体 hash），不再套娃；版本资源 numeric FILEVERSION 保持 0.87.0、ProductVersion 字符串带 lean 后缀，WinShunExtract.exe 与 WinShunCaptureApp.dll 补版本资源，Package 步逐项断言（licenses、版本资源、单层、校验和、空 data、无预设残留）。Scoop bucket 删除（存量 Scoop 安装仍识别，不再有 bucket 更新），CNB 镜像脚本与 tools 整删。README（中英）与四随包插件 README、docs/plugins.md 改 lean 口径：未签名+SmartScreen+校验和核对、便携形态与覆盖升级、随包插件默认启用/预授权、三处远程下载（增强 OCR 包/公式模型/精细 OCR）的来源与 hash pin 及镜像元数据提示、LinkTitles 默认开/MaskSecrets 默认关/剪贴板明文历史；CI 加 README grep 断言防回流。workflow 的 push 触发加 lean-fix-*，run 名取提交信息。
- B8：引入项缺口——#586 探针右端断言改靠左、#586/#548 文档与截图场景清理、空格预览说明书章节恢复；#711/#694 refused/askAgain 整移植（被拒的延迟渲染复制再问一次、本机标记带本机标识，远程桌面另一台的 Win顺 标记不再误认自有条目）；Markdown 预览只加载同文件夹图片（文档守卫、排版与过滤三处同一判定：相对子目录与同目录 file: 放行，UNC/绝对路径/带 scheme/host/`../`/junction 指向外部一律拦，父目录图片为有意行为变更）；单列全空表每行记一个空格（1×1/2×1/3×1 不再合并成一条，与 2×2 也不合并，混合单列空行不变）；剪贴板诊断格式表补 `Art::Table ClipFormat`、`word_plain_text` 按 RTF 是否保留如实置位，说明书 Word 条目改述小选区保留格式。附带：pending notice 文件导入改按通知自身 createdMs 排序（同 tick 写入 mtime 相同曾使队列头随机，B6 修复）；Word RTF 门以伪造 WINWORD.EXE owner 入 tst_clipremote（小选区无图保留 RTF、带图/超限纯文本、全空表保留）。
- B5.4：收藏管理最小恢复（Q2）——结果列表 tab 1 现有收藏行后加「收藏管理」区：分组选择（全部/未分组/各组）+ 新建/重命名分组，收藏列表逐行编辑名称/关键词/所属分组（命令收藏只改这三项），圆盘开关行恢复；未分组筛选在无分组/未分组为 0 时不再被归一化为全部。新建命令/快捷键、导入导出、排序、添加应用不恢复。

- B5.3：任务栏 4 开关恢复 UI 行——系统整合页追加 tab 3「任务栏」（系统搜索接管：Win+S、开始菜单打字；托盘图标：左/中键动作，行与文案按删除前原样恢复，任务栏搜索框不恢复）；AiSettings 目录补 taskbar section 与 4 条条目（tab 3），快捷键页 Win+S 链接行恢复，NavigationProbe 托盘断言改指 tab 3。
- B5.2：系统整合页 tab 编号修正——AiSettings 目录 files_and_dialogs 条目 tab 1/2/3 改为与实际页一致的 0/1/2（文件管理器/文件夹菜单/对话框），Shortcuts 去设置目标与 Preview 探针同步。
- B5.1：设置搜索目录对齐实际行（删 AI 助手页与死词、玻璃参数条目）；web 在场单源定义（用户本地安装的 winshun.web 才算，随包残留不算），不在场时设置搜索、深链与网页设置入口落插件页并在页内说明；圆盘开关条目改指结果列表 tab 1（开关行随 B5.4 恢复）。
- B7：存量残留与覆盖升级——已移除官方插件（bookmarks/break/cloudbackup/devtools/expander/explorer-tabs/gestures/kill/localmodel/modelview/ocr-search/semantic/topmost/translate/web/switches，sync/go 不在清单）在随包 `plugins\` 里的旧副本不再加载，设置 › 插件页列出并可一键删除（链接只删链接本身、manifest 损坏/id 不一致分别标注，删除走安全删除不进回收站）；同一 id 在你的插件文件夹里是本地安装，正常加载、卡片标「非随包」，手动放进随包 `plugins\` 的也会被跳过，本地装回走「添加插件」。旧 `bin\ws.exe`/`WinShunMcp.exe` 同样列出删除，PATH 条目只提示手动清。所有插件文件夹删除改走安全删除（先改名到 `.winshun-remove-<uuid>` holder、迭代扫描永不跟随链接、未知链接类型停删保留），普通卸载/更新清扫/数据目录同规格；被随包版遮蔽的用户副本可在卡片菜单删（不动运行中的随包版与配置/密码/数据），装不比随包新的版本先提示。设置同步不再传播已删功能与已删插件的键（web 站点配置除外，继续同步；cloudbackup 配置保留但不跨机），load 清理与同步清单共用一张表。switches 插件不在场时迁移不再建 Enabled/Confirmed，标记照写。
- B6：失败不再静默——启动器底栏 pending 通知队列（上限 50、7 天过期、同键去重、点击逐条确认，未点击不算已告知；flash/search 不覆盖），DropPie helper 失败与热键被占用（keyTaken）走队列，点击确认才落盘 told；截图独立进程的保存失败/贴图分组/编辑器打开失败/PrtScn 设置失败以 notice 文件投递主程序导入队列，成功不入队；四处空 connect（打开失败、插件动作失败、按键模拟失败、文件夹菜单）入队带稳定键；F-02 逐项处置（热键注册失败入队+设置行保留、索引位置/Explorer 重启/自启移除/更新后未提权入队、内容索引暂停 flash、clipboardIsNew 功能告知接受不恢复、onboardingCapturePending 已随 B4.7 删除）；托盘/双击动作指向已删插件时打开启动器 flash 说明，设置页动作列表标注「暂不可用」。不恢复 Windows 通知。
- B5：设置面归位（搜索目录对齐、web 在场门控、集成页 tab 修正、任务栏 4 开关恢复、收藏管理最小恢复）。
- B4：死模块整删/瘦身（收藏后端瘦身、AI 面、插件库/更新管道、拾穗残留、首启引导）。
- B3：安装器组件整删（installer/、verify-installer、release.ps1、--setup-page/--take-autostart 入口）；只出便携包，升级靠覆盖解压。`setupInstalled()` 保留以识别共存的上游安装版。
- B2：随包配置脱敏——zip 只带空 `data/` 目录，不再有作者本机 ini/capture.ini 预设；全新解压直达主界面（无首启引导），四随包插件（tools/capture/localsend/archive）默认启用（官方插件权限为出厂预授权，capture 热键需在设置页手动录制，localsend 网络范围回 private）；覆盖解压不冲已有 data。Golden diff 裁决：预设与空 profile 的 27 处差异均为个人偏好/历史状态/预授权，无一烘焙为代码默认。
- B1：空格预览 Markdown 选字后 Ctrl+C 复制选中文字（不再复制文件）；web/cloudbackup 插件配置与未知键 load/save 不丢失；CI 恢复最小测试集（tst_clipremote/tst_settings/tst_clipselect/tst_previewinteractions）；#729 空表与标题测试入 CI。

## 发版摘要（0.87.0-lean-20261215）

- **上游基线**：v0.87.0（合并点 `4e632f25`）；lean 版本号保持上游基线 `0.87.0`，应用启动/关于页显示 `0.87.0-lean-20261215`（`CMakeLists.txt` 的 `WINSHUN_LEAN_DATE`）。本轮另从上游 0.94–0.96 单独挑选引入：#691 Markdown 排版预览（`20103b6`）、#711 PowerPoint 表格剪贴板（`1fdf87f`）、#729 空表格与 Word 表格格式（`760ba5a4` + `ef825df1`）。
- **剔除功能**：任务栏搜索框、插件库与 15 个未构建插件、托盘更新角标/更新器/增量包、AI 助手设置页与 MCP/ws 命令行、插件库镜像与 CNB 流程、捐赠/拾穗计划、三套附加界面风格、收藏全局快捷键、#586 工具条第二排等（以 `AGENTS.md` 排除清单为准）。
- **引入的新功能**：Markdown 预览按排版显示并可切源码（记住选择）；PPT/Word 表格复制进历史（含全空表格“空白表格”，PPT 表格可粘回原生表格）；设置侧栏分类文字恢复显示。
- **已知限制**：随包插件版本未加 lean 后缀；`Catalog` 同版本 bundled 覆盖用户副本（只升不降），被遮蔽的用户副本可在插件卡片菜单删除（B7.3）。（`tst_clipremote` 已在 CI 最小集；安装器已整删。）
- 产物数值机制：发版时从该次 CI 的 Package 步摘要与 artifact 回填——zip 名/大小/SHA256 取 `SHA256SUMS.txt` 与摘要，exe 字节数取 zip 内容清单，插件版本取各 `plugin.json`；旧数值不沿用。payload 四插件 archive 1.0.3 / capture 1.1.77 / localsend 1.0.11 / tools 1.2.0（B9 时点，发版复核）；随包无预设，zip 只带空 `data/`。

# WinShun lean 发版说明素材（截至 2026-12-14，历史段落）

> 以下为 2026-12-14 时点的历史素材，与现行状态矛盾处以本文上半与 README 为准：`moved::name` 已随首启引导删除（B4.7）、#694 `refused` 已整移植（B8）、lean 后缀已进 ProductVersion（B9）。

基线：上游 v0.87.0（`4e632f25`）。lean 是精简分支，发布说明可按下面两节取用。
“本分支决定”的上游 issue 字段留空——这些是分支自身的取舍，不是上游 issue。

## 一、相对上游剔除的功能与对应提交

| 功能 | 剔除提交 | issue | 备注 |
|---|---|---|---|
| 应用内更新、匿名统计 | `7e5e7b39`（B6b） | — | `Updater`/`UpdateDelta`/`WinShunUpdate.exe`、设置“更新”块 |
| 插件库（浏览/安装/更新/创建） | `b9e5bd20`、`56f07065`、`94da16ae`；探针 `e0108b3d`/`99a28bec` | — | 本地文件夹/`.zip` 装包保留 |
| 启动下载缺失插件（网关恢复） | `286fa144`（安装链）、`651215f5`（更新器瘦身）、`e0108b3d`/`99a28bec`（恢复 UI 与探针） | — | `moveCaptureSettings` 保留；`moved::name` 已随 B4.7 删除 |
| 托盘“插件有新版本”入口、`consentNeeded` 死回调 | `cd9cd4c5` | — | — |
| 收藏夹设置页、收藏全局快捷键 | `7e1d0c20` | #619 | 仅收藏夹的全局快捷键 |
| 三种界面风格（只留原生） | `17f36ffc`、`a8de4611`、`0ee44298` | — | `setUiStyle` 留空壳 |
| 捐赠、拾穗计划 | `22b19203`、`c73dedb7` | — | — |
| AI 助手页、MCP 服务、`ws` 命令行 | `ef5b84de`、`10f72514`、`1ffc4110`、`35d65834`、`94da16ae` | — | — |
| 任务栏搜索框（连实现） | `13507134` | — | Win+S 的贴任务栏（`taskbar::Spot`）保留 |
| 15 个未构建插件连源码 | `c09b1545` | — | bookmarks/break/cloudbackup/devtools/expander/explorer-tabs/gestures/kill/localmodel/modelview/ocr-search/semantic/topmost/translate/web |
| 系统开关插件的插件侧 | `c09b1545` | — | `switches-plugin` 只留 `platform/`（app/wsbench 编入；`package/` B10 删除） |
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

三项以外，上游 0.87.0 之后的功能（如 #708 的远端剪贴板延迟渲染、#713 的预览跟随）**未合入**（#694 的 `refused` 后于 B8 整移植）；对应上游测试用例在移植 `tests/tst_clipremote.cpp` 时被裁掉，不写进本分支发版说明的“功能”部分。

## 三、口径与产物

- 数值回填机制（B10 注明）：本节数值是历史快照，发版时一律从该次 CI 回填，不沿用旧数——zip 名/大小/SHA256 取 Package 步摘要与 `SHA256SUMS.txt`，exe 字节数与 payload 文件数取 zip 内容清单，插件版本取各 `plugin.json`。历史快照：exe 42,153,472 B（run 49507939684，f98fc331）；外层 zip 59,746,215 B；payload 201 文件。
- 随包插件四个：`winshun.archive 1.0.3`、`winshun.capture 1.1.77`、`winshun.localsend 1.0.11`、`winshun.tools 1.2.0`（发版时按 plugin.json 复核）。
- 随包无预设：zip 只带空 `data/`（B2 脱敏），全新解压直达主界面。
- CI 跑最小测试集（build.yml Test 步）；全套件本地跑。

## 四、已知限制（如实写进发布说明）

1. lean 版本后缀作用于应用显示版本与各二进制 ProductVersion（`0.87.0-lean-<日期>`，`WINSHUN_LEAN_DATE`）；插件版本未加后缀。
2. `Catalog` 现为 bundled 同版本或更新时覆盖用户目录副本（只升不降）；更老或手动改过的用户副本会被随包版本替换，被遮蔽的用户副本可在插件卡片菜单删除。
3. ~~`PluginSettings` 的“暂存版本/立即更新”是恒空管道~~（B4.3 整删，B10 复核 prepare 存量处置）。
4. `winshun.sync` 目录保留但不构建（选项默认 OFF）；`tst_shunsync` 与 `tst_pinclipboard` 两个测试目标随选项一起关闭，后者其余非 sync 用例（钉住/WIC/多屏）因此也不在默认测试集。
5. `switches-plugin` 只剩 `platform/`（`package/` B10 删除），合并上游时不能当整目录删除。
