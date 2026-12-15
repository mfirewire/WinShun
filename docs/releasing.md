# 发布新版本（lean 便携包）

本分支只出便携包：无安装器、无应用内更新、无插件库。发布物是 CI 产出的
`WinShun-<版本>-lean-<日期>.zip` 与 `SHA256SUMS.txt`（B9 落地后）。

## 流程

1. 确认工作树干净、目标提交已在 `lean-fix-*`（或后续 lean 分支）上，CI 全绿
   （构建 + 最小测试集 + Package 断言：空 `data/`、payload 无预设残留）。
2. 更新 `CMakeLists.txt` 的 `WINSHUN_LEAN_DATE` 与 `docs/lean-release-notes.md`，
   提交并等 CI 绿。
3. 下载 CI artifact 的 zip，核对：单层结构、含 `WinShun/data/` 空目录条目、
   exe 版本字符串带 lean 后缀、SHA256 与 `SHA256SUMS.txt` 一致。
4. 设备验收：全新解压首启（直达主界面、四随包插件默认启用）、覆盖解压升级
   不冲已有 `data`。
5. 打 tag `v<版本>-lean-<日期>`，建 GitHub Release 上传 zip 与 SHA256SUMS，
   发布说明取 `docs/lean-release-notes.md` 对应条目，并明示：未签名
   （SmartScreen 提示）、随包插件默认启用及官方权限预授权、远程 OCR/模型
   下载来源。

## 不做

- 不出安装包、离线包、增量包；不推 WinGet/Scoop bucket（bucket 已删，
  Scoop 运行时检测保留给存量安装）；不做 CNB 镜像。
