# README wording (lean B9): the disclosures must stay, the upstream
# install/library wording must not come back. Negations ("no plugin
# library") are fine; the banned strings are the actionable ones.
# Run from the repository root; build.yml and docs.yml both call this
# one copy so the check cannot drift between the two workflows.
Set-Location (Split-Path $PSScriptRoot -Parent)
$ErrorActionPreference = 'Stop'
$readme = Get-Content README.md -Raw
foreach ($want in '未签名', 'SmartScreen', 'SHA256SUMS.txt', 'Get-FileHash',
    '默认启用', '预授权', 'LinkTitles', 'MaskSecrets', '明文',
    '增强 OCR 包', '公式识别模型', '精细 OCR', 'ModelScope',
    'gh-proxy.com', '镜像站能看到', '覆盖', 'data\\',
    'not code-signed', 'on by default', 'pre-authorization',
    'plain text', '无痕', 'incognito', 'Enhanced OCR package', 'Formula recognition model',
    'Fine OCR model', 'mirror sees') {
  if (-not $readme.Contains($want)) { throw "README.md lacks disclosure: $want" }
}
foreach ($banned in 'setup.exe', 'scoop bucket add', 'winget install',
    'lcstp.com', 'cnb.cool/lcstp/WinShun/-/releases', '插件库里安装',
    '插件库中安装', '安装并启用', 'Install and enable',
    'Plugin library', 'offline-setup', '首启引导里', 'first-start setup pages') {
  if ($readme.Contains($banned)) { throw "README.md still carries upstream wording: $banned" }
}
foreach ($pluginReadme in 'plugins/winshun.tools/README.md',
    'src/archive-plugin/package/README.md',
    'src/capture-plugin/package/README.md',
    'src/localsend-plugin/package/README.md') {
  $text = Get-Content $pluginReadme -Raw
  foreach ($banned in '插件库里', '插件库中', '安装并启用', 'MCP 工具', 'MCP tools',
      'Plugin library', 'from the plugin library', 'in the plugin library',
      'welcome guide', 'Welcome guide', 'Install and enable') {
    if ($text.Contains($banned)) { throw "$pluginReadme still carries upstream wording: $banned" }
  }
  if (-not $text.Contains('默认启用') -and -not $text.Contains('on by default')) {
    throw "$pluginReadme does not say bundled/on-by-default"
  }
}
$pluginsDoc = Get-Content docs/plugins.md -Raw
if (-not $pluginsDoc.Contains('没有插件库')) { throw 'docs/plugins.md does not state there is no plugin library' }
if ($pluginsDoc.Contains('默认全部关着')) { throw 'docs/plugins.md still says bundled plugins are off by default' }
# The user-facing docs get the same treatment (RW, audit B):
# actionable upstream wording must not come back in any of them.
# Negations ("no plugin library") are fine; the banned strings
# are the ones that send a reader to a removed feature.
$docRules = [ordered]@{
  'docs/使用说明.md' = @{
    want = @('收藏管理', '默认启用', '没有 Scoop bucket', '密码管理器、无痕浏览复制的内容也记录')
    banned = @('scoop bucket add', 'scoop install', 'scoop update', 'scoop uninstall',
      '完整离线安装包', '重新运行安装程序', '为所有用户安装', '插件库里', '插件库中', '首启引导里')
  }
  'docs/features.en.md' = @{
    want = @('Favorites management', 'on by default', 'no plugin library', 'private browsing')
    banned = @('Plugin library', 'from the plugin library', 'in the plugin library',
      'welcome guide', 'favorites settings page', 'Settings › Plugins › Library',
      'the library lists', "Setup's last page", 'first-run guide picks')
  }
  'docs/plugins.md' = @{
    want = @('没有插件库', '默认启用')
    banned = @('插件库里', '插件库中', 'MCP 工具', 'structuredContent', '4 套视觉风格',
      'ws plugin', '安装新的安装包', '设置 → AI 助手 打开')
  }
  'docs/plugins.en.md' = @{
    want = @('no plugin library', 'on by default')
    banned = @('Plugin library', 'from the plugin library', 'in the plugin library',
      'MCP tool', 'structuredContent', 'ws plugin', 'Install and enable',
      'all 4 themes', 'all off until', 'Settings → Plugins → Library', 'AI assistants first')
  }
}
foreach ($doc in $docRules.Keys) {
  $text = Get-Content $doc -Raw
  if ($text.Contains([char]0xFFFD)) { throw "$doc contains U+FFFD (mojibake)" }
  foreach ($want in $docRules[$doc].want) {
    if (-not $text.Contains($want)) { throw "$doc lacks lean wording: $want" }
  }
  foreach ($banned in $docRules[$doc].banned) {
    if ($text.Contains($banned)) { throw "$doc still carries upstream wording: $banned" }
  }
}
# No empty queued lambda may swallow a failure notice again
# (the non-elevated drop pie's notify, audit A P2-1).
foreach ($src in 'src/app/App.cpp', 'src/app/Launcher.cpp',
    'src/capture-plugin/CaptureApp.cpp') {
  $code = Get-Content $src -Raw
  if ($code -match '\{\s*\}\s*,\s*Qt::QueuedConnection') {
    throw "$src has an empty queued lambda (a swallowed notice?)"
  }
}
# Settings/capture wording (audit A P2-1): no route to the removed
# plugin library in these two user-facing sources. Scope is only
# these files; comments/.ts/example values elsewhere are not scanned.
foreach ($src in 'src/app/qml/SettingsWindow.qml', 'src/capture/CaptureOcr.cpp') {
  $code = Get-Content $src -Raw
  foreach ($banned in '去插件库', '插件库里') {
    if ($code.Contains($banned)) { throw "$src still routes to the plugin library: $banned" }
  }
}
Write-Host 'README wording ok'
