<p align="center">
  <img src="docs/images/icon.png" width="128" height="128" alt="Win顺 app icon">
</p>

<h1 align="center">Win顺 · WinShun</h1>

<p align="center">
  <b>双击 Ctrl，搜遍整台电脑</b><br>
  免费开源的 Windows 文件搜索和快速启动器<br>
  <sub>Press Ctrl twice, search your whole PC — a free, open-source file search and launcher for Windows</sub>
</p>

<p align="center">
  <a href="https://github.com/mfirewire/WinShun/releases"><img src="https://img.shields.io/badge/%E4%B8%8B%E8%BD%BD-Download-blue" alt="Download"></a>
  <img src="https://img.shields.io/badge/Windows-10%20%7C%2011-0078D4" alt="Windows 10 | 11">
  <img src="https://img.shields.io/badge/x64-64--bit-blue" alt="x64">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="MIT"></a>
  <a href="https://linux.do"><img src="https://img.shields.io/badge/LINUX%20DO-%E7%A4%BE%E5%8C%BA%20Community-1f1f1f" alt="LINUX DO 社区"></a>
  <a href="https://deepwiki.com/LingCore/WinShun"><img src="https://devin.ai/assets/askdeepwiki.png" alt="Ask DeepWiki" height="20"></a>
</p>

<a id="screenshots"></a>

<p align="center">
  <a href="https://github.com/mfirewire/WinShun/releases"><b>⬇️ 下载 Download</b></a> ·
  <a href="docs/使用说明.md">📖 使用说明</a> ·
  <a href="docs/截图.md">🖼️ 截图 Screenshots</a> ·
  <a href="docs/lean-release-notes.md">精简版说明 lean notes</a> ·
  <a href="#english">🌐 English</a>
</p>


---

<a id="中文"></a>

## 中文

> **这是精简版（lean）**：上游 [LingCore/WinShun](https://github.com/LingCore/WinShun) v0.87.0 的个人精简分支，只出便携 zip，没有安装包、应用内更新、插件库、AI 助手/MCP/`ws` 命令行、任务栏搜索框、捐赠/拾穗和附加界面风格（只留精修原生）；随包插件只有小工具、截图与录屏、局域网传输、压缩包搜索四个。剔除清单与发版说明见 [docs/lean-release-notes.md](docs/lean-release-notes.md)。要完整版请用上游。

### Win顺 是什么

连按两下 `Ctrl`，屏幕上弹出一个搜索框，边打字边出结果，按 `Enter` 打开。文件、文件里的字、应用、系统设置、剪贴板历史，都在这一个框里找。

- ⚡ **快**：直接读 NTFS 主文件表建索引，三百多万个文件几秒建好，搜一次只要几毫秒；新建、改名、删除马上搜得到。不用装 Everything。
- 🀄 **懂中文**：拼音全拼、首字母都能搜，`ndbg` 就能找到“年度报告”；打错同音字也找得到。
- 🔒 **免费、不上传**：MIT 开源，不要账号，索引和历史只存在你的电脑上。

### 三步上手

1. 到 [Releases](https://github.com/mfirewire/WinShun/releases) 下载 `WinShun-<版本>-lean-<日期>.zip` 和同页的 `SHA256SUMS.txt`，先核对校验和（见[下载与校验](#下载安装)），解压到任意文件夹，运行里面的 `WinShun.exe`。本分支的程序**未签名**（没有代码签名证书），Windows SmartScreen 提示“已保护你的电脑”时，点 **更多信息 → 仍要运行**；先核对校验和再运行。
2. 没有首启引导：全新解压直接进主界面。设置、索引、剪贴板历史都在 exe 旁边的 `data` 文件夹里（便携形态），整个文件夹可以拷走。随包四个插件默认启用（官方插件权限为出厂预授权，见[插件](#插件)）；截图热键没有预设，在截图设置页手动录制。
3. 连按两下 `Ctrl`，打字，按 `Enter` 打开。再按两下 `Ctrl` 或按 `Esc` 关掉。

### 能做什么

| | 功能 | 一句话说明 |
|:-:|---|---|
| 🔍 | [搜文件](docs/使用说明.md#搜文件) | 按名字、拼音、首字母找；本机磁盘、U 盘、NAS 和共享文件夹、WSL 都能搜 |
| 📄 | [搜文件里的字](docs/使用说明.md#搜文件里的文字) | Word、Excel、PPT、PDF、WPS、RTF、epub 电子书和文本、代码，结果显示命中的那一行，正文也认异形拼写（cafe/café、m2/m²、简繁，默认开启，可在设置关闭；加双引号按原样找）；每份 Excel 工作簿最多搜索 64 MiB 提取文字；升级后内容索引会自动重新读取一遍，期间搜索照常、结果渐进变全，降级回旧版会重置内容索引（建议先备份数据目录）；可以用正则表达式，也能直接写 `*.docx`、`ext:py` 指定只读哪类文件 |
| 🗂️ | [搜索面板](docs/使用说明.md#搜索面板筛选和排序) | `Ctrl+E` 展开：按类型、时间、大小、位置、名称筛选，常用条件可存成一点就用的快捷筛选，按列排序，大图浏览 |
| 👀 | [预览](docs/使用说明.md#预览文件) | `Alt+P` 看图片、文档、PDF、`.bin` 等二进制文件的只读十六进制视图（前 256 KB、不锁文件，可切信息卡）、压缩包里有什么（点文件直接看图片/文本/表格/文档/PDF 页/邮件/字体等，包中包可列清单看里面一层，不解压到磁盘；资源管理器里双击进压缩包选中文件按空格也直接看包里的文件），展开搜索面板时在面板内并排预览 |
| 🚀 | [应用和系统设置](docs/使用说明.md#打开应用和系统设置) | 开始菜单里的应用和约 1200 个设置页，`vsc`、`网卡` 都能找到；解压就用的便携软件也能加进来，应用可以起别名；可以加一个把应用排成图标网格的“应用”标签，还能切换已打开的窗口 |
| 📋 | [剪贴板历史](docs/使用说明.md#剪贴板历史) ¹ | 代替 `Win+V`，保存文字、图片和文件，支持分组查找、悬停预览、单条快捷键与自定义面板快捷键 |
| 📂 | [“打开”“另存为”对话框](docs/使用说明.md#打开另存为对话框) ² | 对话框旁多一个搜索框；`Ctrl+G` 转到文件管理器正开着的文件夹 |
| 🖱️ | [在资源管理器里](docs/使用说明.md#在资源管理器里) ² | 双击空白处弹出常用文件夹，可一层层走进子文件夹；在文件列表里直接打字就搜 |
| ⭐ | [收藏夹](docs/使用说明.md#收藏夹) | 给常用的文件、文件夹、应用起个关键词，一打就开；收藏管理可改名、改关键词、分组（新建命令/快捷键、导入导出、排序不恢复） |
| 🎨 | [外观和备份](docs/使用说明.md#外观设置和备份) | 精修原生一种风格，自选字体与界面大小；设置自动备份，换电脑一键迁移 |

¹ 默认打开（剪贴板历史），可在设置里关。　² 默认关着，用的话在设置里打开。

每个功能的截图见 **[截图](docs/截图.md)**，详细用法见 **[使用说明](docs/使用说明.md)**。

### 插件

随包四个插件，**默认启用**。官方插件不走权限确认弹窗，所以默认启用等于出厂预授权：截图与录屏带 `elevated` 等权限，局域网传输带 `network:listen`（TCP 53317–53320、UDP 53317，接收范围默认专用/域网络与本机热点，公用网络要点一下才接收；自动接收默认关）。不想要的在 **设置 › 插件** 里关掉，关掉后写配置、以后尊重你的选择。没有插件库；别的插件用“添加插件”从本地文件夹/`.zip`/`.wsplugin` 装，装之前会列权限让你确认。

| 插件 | 怎么用 | 从哪来 |
|---|---|---|
| 小工具 | `= 1+2*3` 计算（只打 `=` 列出算过的账），`12 inch to cm` 换算，`#ff8800` 颜色，还有时间戳、UUID、Base64、哈希 | 随包，默认启用 |
| [截图与录屏](docs/使用说明.md#截图) | 截图、标注、打码、聚光灯、长截图、贴图（可分组、历史贴图总览与删除）、录屏和 GIF、演示白板；热键在设置页手动录制。截图翻译要另装翻译插件，本分支不随包 | 随包，默认启用 |
| 局域网传输 | `传`，和开着 [LocalSend](https://localsend.org) 的手机、电脑互传文件 | 随包，默认启用 |
| [压缩包搜索](src/archive-plugin/package/README.md) | 按文件名找 zip、7z、rar、tar.gz 等压缩包里的文件：直接搜，或打 `zip 名字` 只看压缩包里的；后台只读文件列表，不解压 | 随包，默认启用 |

上游其余插件（翻译、本地模型、语义搜索、云备份、书签、结束进程等）本分支不构建、不随包；本地装回走“添加插件”装进你的插件文件夹（手动放进随包 `plugins\` 的已移除官方插件会被跳过不加载，设置页会列出并可删除）。

想自己写插件：零代码的 `plugin.json`、任意语言的脚本都行，附 Python / PowerShell / C++ SDK，并支持零依赖的主程序原生界面（`hostUi`），见 [插件文档](docs/plugins.md)。

### 常用按键

| 按键 | 作用 |
|---|---|
| 双击 `Ctrl` | 打开 / 关闭搜索框（可以改成双击 `Alt`、`Shift`，或 `Alt+Space` 这类组合键） |
| `Enter` | 打开 |
| `Ctrl+Enter` | 打开所在文件夹 |
| `Ctrl+Shift+Enter` | 以管理员身份运行 |
| `Ctrl+1`～`Ctrl+9` | 打开第几项 |
| `Tab` | 切换范围：全部 / 文件 / 内容（打开了“应用”标签时还有应用） |
| `Ctrl+E` | 展开成搜索面板 |
| `Alt+P` | 预览 |
| `Ctrl+S` | 排序：最匹配 / 最新 / 最早 |
| `Ctrl+C` / `Ctrl+Shift+C` | 复制文件 / 复制路径 |
| `Ctrl+G`（在对话框里） | 转到文件管理器正开着的文件夹 |
| `Ctrl+,` | 打开设置 |

全部按键见 [快捷键总表](docs/使用说明.md#快捷键总表)。

### 搜索小技巧

| 这样打 | 意思 |
|---|---|
| `报告 2024` | 名字里同时有“报告”和“2024”，顺序不限 |
| `ndbg`、`niandubaogao` | 拼音首字母、全拼 |
| `cafe`、`strasse`、`abc3` | 找到 `Café`、`Straße`、`ＡＢＣ３`，反过来也行。加引号可保留拼写区别 |
| `步骤1`、`步骤10` | 分别找到 `步骤①`、`步骤⑩`。圈号按完整数字匹配，搜 `1` 不会把 `⑩` 算进去 |
| `H2O`、`m2` | 找到 `H₂O`、`m²`。直接输入上下标时保留两者的区别 |
| `图书馆`、`圖書館` | 名称与正文默认互搜；可在「设置 › 结果列表 › 显示与预览 › 附加搜索源与匹配模式」关闭「简繁体互认」（正文还受「内容异形互认」控制） |
| `がいど`、`ガイド`、`ｶﾞｲﾄﾞ` | 平假名、片假名、半角片假名互认，保留浊音、半浊音和大小假名的区别 |
| `"年度 报告"` | 引号里的当成一个整体 |
| `!草稿` | 不要名字里有“草稿”的 |
| `*.pdf`、`ext:pdf,docx` | 按扩展名找 |
| `报告 \| 总结` | 有“报告”或有“总结” |
| `项目\readme` | 在名字含“项目”的文件夹里找 readme |
| `D:\My Files\` | 直接进到这个文件夹，列出里面的东西 |
| `>ipconfig /all`、`>regedit` | 运行命令，和 `Win+R`、命令提示符一样；只打 `>` 列出运行过的 |
| `size:>10mb`、`dm:7d` | 大于 10 MB、7 天内改过 |

更多写法（正则、类型筛选等）见 [搜索语法](docs/使用说明.md#搜索语法)。

### 下载安装

只出便携包：到 [Releases](https://github.com/mfirewire/WinShun/releases) 下载 `WinShun-<版本>-lean-<日期>.zip`（单层，解开就是 `WinShun\` 文件夹）和并列的 `SHA256SUMS.txt`。系统要求：Windows 10 或 11，64 位。没有安装包、离线包、Scoop bucket、WinGet 包和镜像站；以前用 Scoop 装的存量副本仍会被识别，但不再有 bucket 更新。

**未签名与校验和**：本分支的 exe/dll 没有代码签名，SmartScreen 会提示“已保护你的电脑”（**更多信息 → 仍要运行**）。运行前先核对校验和：在 zip 所在文件夹开 PowerShell，运行 `Get-FileHash .\WinShun-<版本>-lean-<日期>.zip -Algorithm SHA256`，结果应与 `SHA256SUMS.txt` 里该文件那一行一致；不一致就不要运行，重新下载。

**便携形态与覆盖升级**：exe 旁边的空 `data\` 文件夹使它成为便携版，设置、索引、剪贴板历史都存在 `data\` 里，整个文件夹可拷到 U 盘或别的电脑。升级：退出 Win顺，把新版 zip 解压覆盖到同一位置，`data\` 不会被冲掉（新包只带空 `data\`）；整目录替换式同步工具仍可能清掉 `data\`，用之前先备份。删掉 `data\`（先退出）则改用 `%APPDATA%\WinShun` 等本机位置。本分支不检查更新、不自动升级。

<details>
<summary><b>管理员权限</b>：平时不用；哪些情况会受影响</summary>

- **平时不用**：Win顺 以普通权限运行。便携版默认一个个文件夹走一遍来建索引，第一次慢一些，之后实时跟上改动；在设置 → 搜索范围 → 磁盘 → 索引方式里可以装上索引服务（读 NTFS 主文件表和变更日志，几秒建好），或以管理员身份重新启动。装索引服务时服务程序复制到 `%ProgramFiles%\WinShun Service`，只有管理员能改；以前装过的，设置里会提醒并有“修复”按钮。
- **能看到哪些文件**：和 Everything 一样，装了索引服务时索引里有整块盘的文件名，包括这台电脑上其他用户的；没有权限的文件照样打不开。没装服务时只索引你选的文件夹（设置 › 搜索范围 › 文件夹，默认桌面、文档、下载、图片等），改动实时跟上，每天再整个核对一遍。
- **管理员直读**：管理员账户可以在设置 → 搜索范围 → 磁盘 → 索引方式里选“管理员直读”，整个程序以管理员身份运行、直接读盘。
- **以管理员身份运行的程序**：Windows 不让普通权限的程序往它们里面打字。往这样的窗口里粘贴时，装了索引服务的由服务替你按一次粘贴键（设置 › 剪贴板 › “粘贴到以管理员身份运行的程序”，默认开启）；没有索引服务或关掉这一项时，Win顺 只复制，提示你按 `Ctrl+V`。它们的“打开”“另存为”对话框旁也有搜索框：装了索引服务能直接转到选中的文件夹，`Ctrl+G` 也管用；没装时只能复制选中的路径，要你自己粘贴到路径框里。
- **它们在最前面时双击 Ctrl 没反应**：Windows 也不把发给它们的按键交给普通权限的程序，所以没装索引服务时，这种窗口在最前面，双击 Ctrl（Alt、Shift）没反应；带 Ctrl、Alt、Shift 或 Win 的组合键（比如 `Alt+Space`）照样能用。装了索引服务就没有这个问题，Win顺 自己以管理员身份运行（管理员直读）时也没有。
- **打开的东西是普通权限**：从 Win顺 打开的文件和应用都以普通权限运行，只有 `Ctrl+Shift+Enter` 才以管理员身份运行。常用管理员身份开的程序（比如终端），可以在 **设置 › 结果列表 › 操作习惯** 里打开“记住以管理员身份运行”（默认关闭）。

</details>

### 联网与隐私

不上传文件和索引，不检查更新，没有遥测。会联网的只有下面这些，都是你触发或可关的：

- **远程下载三处（按需，全部 SHA-256 校验后才用）**：
  1. **增强 OCR 包** `WinShun-ocr-ppocr-v6-ort1.30.0-x64.zip`（约 12 MB，含 ONNX Runtime 与 PP-OCRv6 tiny 模型）：在设置 › 剪贴板 › 记录里点下载时，从上游 `github.com/LingCore/WinShun` 的 v0.87.0 Release 取，GitHub 文件默认先走 `gh-proxy.com`、`ghfast.top` 两个加速镜像，失败或校验不符换源、最后回官方原站；包内逐文件大小与 SHA-256 写死在 `resources/ocr/package.json`。也可以从本地文件安装。ONNX Runtime 的 dll 不随 zip 附带、随这个包运行时下载，其许可证文本在包的 `licenses\onnxruntime\` 里（zip 里也附了一份）。
  2. **公式识别模型**（Pix2Text MFR 1.5，约 115 MB）：第一次用公式识别时下载，依次试 CNB 上上游的副本（`cnb.cool/lcstp/WinShun` 的 `formula-mfr-1.5`）、`hf-mirror.com`、`huggingface.co`（固定提交），三个文件大小与 SHA-256 写死在代码里。
  3. **精细 OCR 模型**（PP-OCRv6 rec small，约 21 MB）与可选的**其他语言识别模型**（PP-OCRv5 rec mobile）：从 ModelScope 的 `RapidAI/RapidOCR`（v3.10.0）下载，大小与 SHA-256 写死在代码里。

  镜像站能看到下载请求的元数据（你的 IP、取了哪个文件），但文件内容靠 SHA-256 校验，镜像改不了内容。
- **链接标题自动抓取（默认开）**：复制一个链接时，Win顺 会自动请求这个链接抓标题（`LinkTitles` 默认开，可在设置里关）；内网链接也会被访问，抓取会暴露“刚复制了这个链接”的时序。不想被抓就关掉。
- **剪贴板历史明文存本机**：历史存在 `data\` 里的 SQLite 数据库，明文、无加密；**敏感内容遮罩默认关**（`MaskSecrets` 默认关，可在设置里开），密码管理器与无痕浏览复制的密码也会进历史，明文、可搜索、进备份。
- **网站图标与搜索建议**：显示网页搜索结果时取一次网站图标；只有在网站关键词后打字时才把字发给那个网站取建议（可关）。网页搜索插件本分支不随包，本地装了才有。
- **局域网传输**：随包默认启用，在局域网监听（见[插件](#插件)）；接收默认要你确认，自动接收默认关。

### 最近更新

精简版的变更见 [docs/lean-release-notes.md](docs/lean-release-notes.md) 与 [Releases](https://github.com/mfirewire/WinShun/releases)；上游各版说明在 `docs/release-notes/`，是上游历史，不代表本分支功能。

### 常见问题

<details>
<summary><b>和 Everything、Listary 有什么区别？</b></summary>

Win顺 自己建索引，不用装 Everything。文件名、拼音、应用和文件内容在一个框里搜，针对中文做了优化。对话框里有和 Listary 一样的 `Ctrl+G` 和搜索框，但不嵌进资源管理器窗口。

</details>

<details>
<summary><b>双击 Ctrl 和别的软件冲突？</b></summary>

Listary、PowerToys 的“查找鼠标”默认也用双击 Ctrl，关掉其中一边就行，或者让 Win顺 改用双击 Alt 或 Shift、只认左边或右边的键（设置 › 快捷键 › 打开 Win顺 › 双击哪个键、用哪一边；输入法用 Shift 切换中英文的，双击 Shift 会切换两次，最后回到原来的状态）。也可以在 Win顺 里改用别的组合键。游戏全屏、藏起鼠标时，Win顺 默认不响应双击 Ctrl。

</details>

<details>
<summary><b>AutoHotkey 改的键在 Win顺 里不起作用？</b></summary>

选了“管理员直读”时，Win顺 以管理员身份运行，Windows 不让普通权限的程序拦截发给它的按键。换回别的索引方式，或用 AutoHotkey 的 UI Access 模式、以管理员身份运行脚本。

</details>

<details>
<summary><b>占多少内存？索引能不放 C 盘吗？</b></summary>

- **内存**：用着的时候主要是文件索引，每 100 万个文件约 30 MB；三百万个文件的电脑上，搜索时整个程序约 150～230 MB。关掉搜索框约 20 秒后，Win顺 把用不着的内存还给系统，任务管理器里降到几十 MB（留着的是下次呼出要用的那部分）；系统内存已用到 70% 以上、可用内存又不到 4 GB 时，下次呼出和搜索要用的那部分先留着（还回去马上被别的程序占走，下次搜索要从硬盘一点点读回来，会卡几秒），其余照常归还。想看内存花在哪、闲着时为什么没降下来，打开 **设置 › 运行状况**。
- **索引位置**：在 **设置 › 常规 › 索引位置** 里，可以移到其他内置硬盘。

</details>

<details>
<summary><b>索引很慢，或者出了问题？</b></summary>

内容索引反复合并失败时，先导出诊断，别急着清空索引。旧索引里同一份内容重复编号的问题会在合并时自动处理，各副本都能搜到。

到 **设置 › 常规 › 诊断日志** 点“导出诊断日志”，把打开的文件夹里的 `WinShun-diagnostics.zip` 发到 GitHub Issues 或论坛。诊断包记的是版本、系统、磁盘、索引进度和错误、闪退时停在程序的哪个位置、空格预览最近一次上报的跳过原因或监听恢复情况，以及界面显示、字体和剪贴板按键转发的状态、已装插件的版本和插件日志末尾（字显示不对时先导出再重启），不含设置、剪贴板内容、搜索历史和文档正文。

</details>

<details>
<summary><b>收费吗？会上传数据吗？</b></summary>

完全免费，MIT 开源。不会上传你的文件和索引，索引和历史只存在本机（便携版在 `data\\` 里）。不检查更新、没有遥测；联网的只有[联网与隐私](#联网与隐私)列的三处按需下载、链接标题抓取（默认开可关）、网站图标与搜索建议。

</details>

更多问题见 [使用说明 · 常见问题](docs/使用说明.md#常见问题)。

### 反馈

- **故障与需求**：通过 [故障反馈](https://github.com/mfirewire/WinShun/issues/new?template=1-bug-report.yml) 或 [功能建议](https://github.com/mfirewire/WinShun/issues/new?template=2-feature-request.yml) 提交，便于跟踪处理。提交前请先搜索 [已有 Issues](https://github.com/mfirewire/WinShun/issues)。
- **使用问题**：到 [使用问答](https://github.com/mfirewire/WinShun/discussions/categories/q-a) 提问。
- **交流与分享**：在 [交流区](https://github.com/mfirewire/WinShun/discussions/categories/general) 分享经验，在 [插件与作品分享区](https://github.com/mfirewire/WinShun/discussions/categories/show-and-tell) 展示插件、配置和作品。

### 从源码编译

<details>
<summary>需要 Visual Studio 2022、Qt 6.8 或更新版本、CMake 和 Ninja</summary>

需要 Visual Studio 2022（“使用 C++ 的桌面开发”）、Qt 6.8 或更新版本（推荐 6.12，MSVC 2022 64 位套件）、CMake 3.25+ 和 Ninja。

只想编译、不需要完整历史时，用 `git clone --filter=blob:none https://github.com/mfirewire/WinShun.git`，历史里的截图等旧文件用到时才下载，克隆小很多。

```powershell
./scripts/build.ps1                                # 编译（不跑测试）
./scripts/build.ps1 -Tests 'tst_capture'           # 编译 + 只跑指定的单元测试
./scripts/build.ps1 -QtDir C:\Qt\6.12.0\msvc2022_64 # 指定 Qt（默认用 QTDIR 或 C:\Qt 下最新的版本）
./scripts/build.ps1 -Deploy                        # 生成可分发的文件夹 dist\WinShun
```

也可以用 Qt Creator 或 VS Code（CMake Tools）打开，预设见 `CMakePresets.json`。源码结构和设计见 [docs/architecture.md](docs/architecture.md)，踩过的坑见 [docs/pitfalls.md](docs/pitfalls.md)。

发版走 CI 便携 zip，流程见 [docs/releasing.md](docs/releasing.md)；改代码前先读 [AGENTS.md](AGENTS.md) 的 lean 排除清单。

</details>

---

<a id="english"></a>

## English

> **This is the lean fork**: a personal slimmed branch of upstream [LingCore/WinShun](https://github.com/LingCore/WinShun) v0.87.0. Portable zip only — no installer, in-app updates, plugin library, AI assistant/MCP/`ws` CLI, taskbar search box, donate/gleaning, or extra UI styles (Refined native only); four bundled plugins: Tools, Screenshot and recording, LAN transfer, Archive search. See [docs/lean-release-notes.md](docs/lean-release-notes.md). For the full version, use upstream.

### What is WinShun

WinShun (Win顺, "Windows made smooth"): press `Ctrl` twice and a search box pops up, with results as you type; `Enter` opens one. Files, the text inside them, apps, Windows settings and your clipboard history are all found from this one box.

- ⚡ **Fast**: it reads the NTFS master file table directly, so three million files are indexed in seconds and a search takes milliseconds; new, renamed and deleted files show up at once. No Everything install needed.
- 🀄 **Made for Chinese too**: full pinyin and initials work (`ndbg` finds 年度报告), even a mistyped homophone.
- 🔒 **Free and private**: MIT-licensed, no account; the index and history stay on your PC. The interface comes in English and Simplified Chinese.

### Get started

1. Download `WinShun-<version>-lean-<date>.zip` and the `SHA256SUMS.txt` beside it from [Releases](https://github.com/mfirewire/WinShun/releases), check the checksum first (see [Download and install](#download-and-install)), unzip anywhere and run `WinShun.exe`. The binaries are **not code-signed**: if SmartScreen says “Windows protected your PC”, click **More info → Run anyway** — after the checksum matches.
2. No first-start setup: a fresh copy goes straight to the main window. Settings, index and clipboard history live in the `data` folder beside the exe (portable); the whole folder can travel. The four bundled plugins are on by default (official-plugin permissions are a factory pre-authorization, see [Plugins](#plugins)); the screenshot hotkey is not preset — record it in the capture settings.
3. Press `Ctrl` twice, type, press `Enter`. `Ctrl` twice again or `Esc` closes it.

### What it does

| | Feature | In one line |
|:-:|---|---|
| 🔍 | [File search](docs/features.en.md#file-search) | By name, pinyin or initials; local drives, USB drives, NAS and network shares, WSL |
| 📄 | [Text inside files](docs/features.en.md#full-text-search) | Word, Excel, PowerPoint, PDF, WPS, RTF, EPUB e-books, text and code, showing the matching line, and contents match variant spellings too (cafe/café, m2/m², Simplified/Traditional, on by default, switchable in Settings; quoted words match as typed); up to 64 MiB of extracted text is searched per Excel workbook; after upgrading, the content index re-reads files once in the background — search keeps working and results fill in — and downgrading to an older build resets the content index (back up the data folder first); regular expressions too, and `*.docx` or `ext:py` typed among the words picks which files to read |
| 🗂️ | [Search panel](docs/features.en.md#file-search) | `Ctrl+E` expands it: filter by kind, date, size, folder and name, save your own quick filters, sort by column, large icons |
| 👀 | [Preview](docs/features.en.md#file-search) | `Alt+P` shows pictures, documents, PDFs, read-only hex dumps for `.bin` and other binary files (first 256 KB, without locking the file, Hex/Info switching) and what is inside an archive (the list only, nothing unpacked) alongside results in the expanded panel |
| 🚀 | [Apps and settings](docs/features.en.md#apps-and-settings) | Start menu apps and about 1,200 Windows settings pages; portable programs you only unzipped too, and apps under names of your own; an optional Apps tab shows the apps as a grid of icons and switches to open windows |
| 📋 | [Clipboard history](docs/features.en.md#clipboard-history) ¹ | Replaces `Win+V` with text, pictures and files, group search, hover previews, per-entry shortcuts and customizable panel shortcuts |
| 📂 | [Open / Save dialogs](docs/features.en.md#open-and-save-dialogs) ² | A search bar beside the dialog; `Ctrl+G` jumps to the folder open in your file manager |
| 🖱️ | [In File Explorer](docs/features.en.md#in-file-explorer) ² | Double-click empty space for your folders and the folders inside them; type in a file list to search |
| ⭐ | [Favorites](docs/features.en.md#favorites) | Give files, folders and apps a keyword to open them; rename, re-keyword and group them in Favorites management (new commands/hotkeys, import/export and sorting are not restored) |
| 🎨 | [Looks and backup](docs/features.en.md#looks-and-settings) | One look, Refined native (精修原生), your font and interface size; settings backups and migration |

¹ On by default (clipboard history); turn it off in the settings.　² Off by default; turn it on in the settings.

Every feature in detail: **[docs/features.en.md](docs/features.en.md)**. Screenshots: **[docs/截图.md](docs/截图.md)**.

### Plugins

Four bundled plugins, **on by default**. Official plugins skip the permission-confirmation dialog, so on-by-default is a factory pre-authorization: Screenshot and recording carries `elevated` and more, LAN transfer carries `network:listen` (TCP 53317–53320, UDP 53317; private/domain networks and this PC's hotspot by default, a public network only once you allow it; automatic acceptance off). Turn any of them off in **Settings › Plugins**; the choice is written to config and respected. There is no plugin library; other plugins install from a local folder/`.zip`/`.wsplugin` via “Add plugin”, with permissions listed for confirmation first.

| Plugin | How | Where from |
|---|---|---|
| Tools | `= 1+2*3` calculator (`=` alone lists past sums), `12 inch to cm`, `#ff8800` colors, timestamps, UUID, Base64, hashes | Bundled, on by default |
| [Screenshot and recording](docs/features.en.md#screenshots-and-recording) | Capture, mark up, redact, spotlight, scrolling screenshots, pins (in groups), MP4 and GIF recording, presenter and whiteboard; record the hotkey in settings. Translating a capture needs a separately installed Translate plugin, not bundled here | Bundled, on by default |
| LAN transfer | `ls ` to send files to and from phones and PCs running [LocalSend](https://localsend.org) | Bundled, on by default |
| [Archive search](src/archive-plugin/package/README.md) | Finds files by name inside zip, 7z, rar, tar.gz and other archives: just search, or type `zip name` for archives only; only the lists of files are read, nothing is unpacked | Bundled, on by default |

Upstream's other plugins (Translate, Local models, Search by meaning, Cloud backup, Bookmarks, Kill, …) are not built or bundled in this branch; install one locally via “Add plugin” into your own plugins folder (a removed official plugin dropped into the bundled `plugins\` folder is skipped, listed in settings, and can be deleted there).

Write your own: a zero-code `plugin.json` or scripts in any language, with SDKs for Python, PowerShell and C++ plus zero-SDK host-rendered native UI (`hostUi`). See [docs/plugins.en.md](docs/plugins.en.md).

### Keys

| Key | Action |
|---|---|
| `Ctrl` twice | Open / close the search box (or Alt or Shift twice, or a shortcut such as `Alt+Space`) |
| `Enter` | Open |
| `Ctrl+Enter` | Show in folder |
| `Ctrl+Shift+Enter` | Run as administrator |
| `Ctrl+1`…`Ctrl+9` | Open the nth row |
| `Tab` | Switch scope: All / Files / Content |
| `Ctrl+E` | Expand to the search panel |
| `Alt+P` | Preview |
| `Ctrl+S` | Sort: best match / newest / oldest |
| `Ctrl+C` / `Ctrl+Shift+C` | Copy the file / copy its path |
| `Ctrl+G` (in a file dialog) | Go to the folder open in your file manager |
| `Ctrl+,` | Open the settings |

All keys: [docs/features.en.md](docs/features.en.md#keys).

### Search tips

| Type | Finds |
|---|---|
| `report 2024` | Names with both words, in any order |
| `ndbg`, `niandubaogao` | Pinyin initials or full pinyin |
| `cafe`, `strasse`, `abc3` | Find `Café`, `Straße`, and `ＡＢＣ３` in either direction. Use quotes to keep spellings distinct |
| `Step1`, `Step10` | Find `Step①` and `Step⑩` respectively. A circled number matches as a unit, so `1` skips `⑩` |
| `H2O`, `m2` | Find `H₂O` and `m²`. Explicit superscripts and subscripts stay distinct |
| `图书馆`, `圖書館` | Either spelling finds the other in names and contents by default; **Match Simplified and Traditional Chinese** in Settings turns it off (contents also need **Match variant spellings in file contents**) |
| `がいど`, `ガイド`, `ｶﾞｲﾄﾞ` | Search across hiragana, katakana and half-width katakana. Voicing and small kana stay distinct |
| `"annual report"` | The exact phrase |
| `!draft` | Leaves out names with “draft” |
| `*.pdf`, `ext:pdf,docx` | By extension |
| `report \| summary` | Either word |
| `project\readme` | readme inside folders named project |
| `D:\My Files\` | Goes into that folder and lists it |
| `>ipconfig /all`, `>regedit` | Runs a command, as `Win+R` or a command prompt would; `>` alone lists those run before |
| `size:>10mb`, `dm:7d` | Over 10 MB, changed in the last 7 days |

Regex, kinds and more: [Query syntax](docs/features.en.md#file-search).

### Download and install

Portable only: download `WinShun-<version>-lean-<date>.zip` (single layer; it unzips to a `WinShun\` folder) and the `SHA256SUMS.txt` beside it from [Releases](https://github.com/mfirewire/WinShun/releases). Requires Windows 10 or 11, 64-bit. No installer, offline setup, Scoop bucket, WinGet package or mirror site; an existing Scoop-installed copy is still recognized, but there are no bucket updates.

**Unsigned, and the checksum**: the exe/dll files have no code signature, so SmartScreen will say “Windows protected your PC” (**More info → Run anyway**). Check first: in the folder holding the zip, run `Get-FileHash .\WinShun-<version>-lean-<date>.zip -Algorithm SHA256` in PowerShell; the result must match that file's line in `SHA256SUMS.txt`. If it does not, do not run it — download again.

**Portable form and upgrading over it**: the empty `data\` folder beside the exe makes the copy portable; settings, index and clipboard history live in `data\`, and the whole folder can go on a USB stick or another PC. To upgrade, quit WinShun and unzip the new zip over the same place: `data\` is not overwritten (the package ships only an empty `data\`). A whole-folder-replace sync tool can still clear `data\` — back it up first. Without `data\` (quit first), it uses `%APPDATA%\WinShun` and friends instead. This branch does not check for updates or upgrade itself.

<details>
<summary><b>Administrator rights</b>: not needed day to day; when they matter</summary>

- **Not needed day to day**: WinShun runs with your normal rights. A portable copy walks the folders one by one for its first index, so that is slower; changes are followed live after that. Settings → Search scope → Drives → Index access can install the index service (reads the NTFS master file table and change journal; millions of files in seconds) or restart it as administrator. Installing the service copies its program to `%ProgramFiles%\WinShun Service`, where only administrators can change it; an older registration gets a warning and a Repair button.
- **Which files you see**: with the index service, as with Everything, the index holds the file names of whole drives, other users' on this PC included; files you have no rights to still won't open. Without it, only the folders you choose are indexed (Settings › Search scope › Folders; desktop, documents, downloads, pictures and the like by default), changes followed live and everything re-checked daily.
- **Direct as administrator**: on an administrator account, Settings → Search scope → Drives → Index access → “Direct (administrator)” runs the whole app as administrator and reads the drives itself.
- **Programs running as administrator**: Windows doesn't let normal-rights programs type into them. Pasting into such a window, the index service presses the paste keys for you where it is installed (Settings › Clipboard › "Paste into programs run as administrator", on by default); without the service, or with that turned off, WinShun only copies and tells you to press `Ctrl+V`. The search bar beside their Open / Save dialogs appears too: with the index service it jumps to the chosen folder and `Ctrl+G` works; without it, only the chosen path is copied for you to paste.
- **Double Ctrl does nothing while they are in front**: Windows doesn't give the keys typed into them to normal-rights programs either, so without the index service double Ctrl (Alt, Shift) does nothing while such a window is in front; a shortcut with Ctrl, Alt, Shift or Win (`Alt+Space`, say) still works. With the index service, or running as administrator (Direct), this doesn't happen.
- **What you open is not elevated**: files and apps you open from WinShun run with your normal rights; only `Ctrl+Shift+Enter` runs one as administrator. For programs you mostly run as administrator (a terminal, say), turn on "Remember “Run as administrator”" in **Settings › Results › Habits** (off by default).

</details>

### Network and privacy

Nothing is uploaded, there is no update check and no telemetry. It goes online only for:

- **Three on-demand downloads (all SHA-256-checked before use)**:
  1. **Enhanced OCR package** `WinShun-ocr-ppocr-v6-ort1.30.0-x64.zip` (about 12 MB; ONNX Runtime plus PP-OCRv6 tiny models): when you click download in Settings › Clipboard › Recording, fetched from upstream `github.com/LingCore/WinShun`'s v0.87.0 release, GitHub files preferring the `gh-proxy.com` and `ghfast.top` mirrors, falling back on failure or checksum mismatch, finally to GitHub itself; per-file sizes and SHA-256 are pinned in `resources/ocr/package.json`. A local file can be installed instead. The ONNX Runtime dll is not in the zip; it arrives with this package at runtime, and its license text is in the package's `licenses\onnxruntime\` (a copy is also in the zip).
  2. **Formula recognition model** (Pix2Text MFR 1.5, about 115 MB): downloaded on first use, trying upstream's CNB copy (`cnb.cool/lcstp/WinShun`, `formula-mfr-1.5`), then `hf-mirror.com`, then `huggingface.co` at a pinned commit; the three files' sizes and SHA-256 are pinned in code.
  3. **Fine OCR model** (PP-OCRv6 rec small, about 21 MB) and optional **other-language recognition models** (PP-OCRv5 rec mobile): from ModelScope's `RapidAI/RapidOCR` (v3.10.0), sizes and SHA-256 pinned in code.

  A mirror sees the download request's metadata (your IP, which file), but contents are SHA-256-checked, so a mirror cannot change them.
- **Link titles fetched automatically (on by default)**: copying a link makes WinShun request it to fetch its title (`LinkTitles` on by default; turn it off in settings). Intranet links are requested too, revealing the timing of the copy. Turn it off if you don't want that.
- **Clipboard history stored in plain text on this PC**: a SQLite database in `data\`, unencrypted; **secret masking is off by default** (`MaskSecrets` off; turn it on in settings). Passwords copied from password managers and from incognito/private browsing windows also enter the history, in plain text, searchable, and included in backups.
- **Site icons and search suggestions**: a site's icon is fetched once when shown; words go to a site only after you type its keyword (can be turned off). The web-search plugin is not bundled; this applies only if you install it locally.
- **LAN transfer**: bundled and on by default, listening on the LAN (see [Plugins](#plugins)); receiving asks you first, automatic acceptance is off.

### What's new

Lean changes are in [docs/lean-release-notes.md](docs/lean-release-notes.md) and [Releases](https://github.com/mfirewire/WinShun/releases); `docs/release-notes/` holds upstream's history and does not describe this branch's features.

### FAQ

<details>
<summary><b>How is it different from Everything or Listary?</b></summary>

WinShun builds its own index, so Everything is not needed. File names, pinyin, apps and file contents are searched from one box, tuned for Chinese. File dialogs get Listary's `Ctrl+G` and a search bar, but WinShun does not embed itself in Explorer windows.

</details>

<details>
<summary><b>Ctrl twice clashes with another program?</b></summary>

Listary and PowerToys' Find My Mouse use it too: turn it off on one side, let WinShun use Alt or Shift twice instead, or count only the left or the right key (Settings › Shortcuts › Open WinShun › Key to press twice / Which side), or give WinShun another shortcut. (An input method that switches language with Shift switches twice on a double Shift, so it ends where it began.) Full-screen games and games that hide the mouse are ignored by default.

</details>

<details>
<summary><b>AutoHotkey remaps don't work in WinShun?</b></summary>

With “Direct (administrator)” chosen, WinShun runs as administrator, and Windows keeps normal-rights programs from intercepting keys sent to it. Pick another index access, or run the script with UI Access or as administrator.

</details>

<details>
<summary><b>How much memory? Can the index leave drive C?</b></summary>

- **Memory**: mostly the file index while in use, about 30 MB per million files; on a PC with three million files the whole app uses about 150–230 MB while searching. About 20 seconds after the search box closes, WinShun gives what it no longer needs back to Windows, and Task Manager shows a few dozen MB (what the next opening needs stays); while 70 % or more of the PC's memory is in use and less than 4 GB of it is left, what the next opening and search need stays (given back then, other programs take it at once and the next search reads it back from the disk for seconds), and the rest goes back as usual. **Settings › Health** shows where it goes, and why it stayed up at rest when it did.
- **Index location**: the index can move to another built-in drive under **Settings › General › Index location**.

</details>

<details>
<summary><b>Indexing is slow, or something is wrong?</b></summary>

If content index merges keep failing, export diagnostics before clearing the index. Merging now handles copies assigned separate IDs by older versions, and every copy stays searchable.

Under **Settings › General › Diagnostic logs**, click “Export diagnostic logs” and attach the `WinShun-diagnostics.zip` from the folder that opens to a GitHub issue. It holds the version, system, disks, indexing progress and errors, where the program stopped if it crashed, the last reported reason for skipping a Space preview or restoring its listener, the installed plugins' versions and the tail of the plugin log, not your settings, clipboard, search history or document text.

</details>

<details>
<summary><b>Is it free? Does it collect data?</b></summary>

Free and MIT-licensed. Your files and index are never uploaded; the index and history stay on your PC (in `data\\` for a portable copy). No update check, no telemetry; it goes online only for the three on-demand downloads, link-title fetching (on by default, can be turned off), site icons and search suggestions listed under [Network and privacy](#network-and-privacy).

</details>

### Feedback

- **Bugs and feature requests**: use the [bug report](https://github.com/mfirewire/WinShun/issues/new?template=1-bug-report.yml) or [feature request](https://github.com/mfirewire/WinShun/issues/new?template=2-feature-request.yml) form so they can be tracked. Please search [existing issues](https://github.com/mfirewire/WinShun/issues) first.
- **Usage questions**: ask in [Q&A](https://github.com/mfirewire/WinShun/discussions/categories/q-a).
- **Discussion and sharing**: exchange tips in [General](https://github.com/mfirewire/WinShun/discussions/categories/general), or share plugins, configurations and projects in [Show and tell](https://github.com/mfirewire/WinShun/discussions/categories/show-and-tell).

### Build from source

<details>
<summary>Needs Visual Studio 2022, Qt 6.8 or later, CMake and Ninja</summary>

Needs Visual Studio 2022 (Desktop development with C++), Qt 6.8 or later (6.12 recommended, MSVC 2022 64-bit kit), CMake 3.25+ and Ninja.

To build without the full history, clone with `git clone --filter=blob:none https://github.com/mfirewire/WinShun.git`: old files such as past screenshots are fetched only when needed, so the clone is much smaller.

```powershell
./scripts/build.ps1                                # build (no tests)
./scripts/build.ps1 -Tests 'tst_capture'           # build and run only the named unit tests
./scripts/build.ps1 -QtDir C:\Qt\6.12.0\msvc2022_64 # pick a Qt kit (default: QTDIR or the newest under C:\Qt)
./scripts/build.ps1 -Deploy                        # make the distributable folder dist\WinShun
```

Architecture, design notes and benchmarks (in Chinese) are in [docs/architecture.md](docs/architecture.md).

Releases are the CI portable zip; see [docs/releasing.md](docs/releasing.md). Before changing code, read the lean exclusion list in [AGENTS.md](AGENTS.md).

</details>

---

## LINUX DO

本项目积极参与并认可 [LINUX DO 社区](https://linux.do)。

WinShun is proud to be part of the [LINUX DO community](https://linux.do).

## 感谢收录 · Thanks

感谢 [果核剥壳](https://www.ghxi.com/winshun.html) 收录 Win顺。

Thanks to [果核剥壳 (ghxi.com)](https://www.ghxi.com/winshun.html) for listing WinShun.

## 许可证 · License

Win顺 以 [MIT 许可证](LICENSE) 发布。Copyright © 2026 LingCore.

WinShun is released under the [MIT License](LICENSE). Copyright © 2026 LingCore.

随附的第三方内容按各自的许可使用，不在 MIT 许可范围内 · Bundled third-party content keeps its own license:

- 图标 · Icons — [Phosphor Icons](https://phosphoricons.com) 2.1.2（MIT），见 · see `third_party/phosphor/LICENSE`；安装后在 · installed in `licenses\`。
- `resources/fonts/` 阿里巴巴普惠体 3.0 · Alibaba PuHuiTi 3.0 — © Alibaba Group，按其免费商用授权随程序附带 · redistributed unmodified under its free commercial-use terms; only the full Regular font is shipped, with heavier UI weights synthesized by Qt. See `resources/fonts/LICENSE.txt`.
- 图片文字识别 · Text recognition — [ONNX Runtime](https://github.com/microsoft/onnxruntime)（MIT）和 · and [PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR) 的 PP-OCRv6 模型 · models（Apache-2.0），见 · see `third_party/ppocr/LICENSE`；安装后在 · installed in `licenses\`。
- 二维码识别 · QR code reading — [zxing-cpp](https://github.com/zxing-cpp/zxing-cpp) 3.1.1（Apache-2.0），见 · see `third_party/zxing-cpp/LICENSE`；安装后在截图插件的 · installed in the screenshot plugin's `licenses\`。
- 公式显示 · Formula drawing — [MicroTeX](https://github.com/NanoMichael/MicroTeX)（MIT）和 · and Latin Modern Math 1.959 字体 · font（GUST Font License），见 · see `third_party/microtex/`；安装后在截图插件的 · installed in the screenshot plugin's `licenses\`。公式识别模型 · The formula recognition model — [Pix2Text MFR 1.5](https://huggingface.co/breezedeus/pix2text-mfr-1.5)（MIT）不随程序附带，用户点“下载模型”后才下载 · is not bundled; it is downloaded only when the user clicks Download model。
- Qt 6.12.1（LGPL-3.0-only；动态链接，dll 可替换）· Qt 6.12.1 under LGPL-3.0-only, dynamically linked so its dlls can be replaced; texts in `licenses\qt\` in the zip, source from [download.qt.io](https://download.qt.io). Qt 的第三方 notices 不在官方 binary archive 里（已核对 archive 内容），随包只有 LGPL/GPL 文本与声明 · Qt third-party notices are not in the official binary archives (checked); the zip carries the LGPL/GPL texts and a notice.
- 拼音读音数据 · Pinyin data — [pinyin-data](https://github.com/mozillazg/pinyin-data)，MIT，见 · see `tools/data/pinyin-data-LICENSE.txt`。常用字的读音以其中的《通用规范汉字字典》（2013）数据为准。
