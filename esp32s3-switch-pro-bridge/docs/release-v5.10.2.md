# v5.10.2 — 高频震动可单独调节

## 更新内容

- 新增串口命令 `rumble high <10–200>`：单独调节高频震动的强度，默认 100，重启后保留。
  适合觉得游戏里短促、尖锐的反馈太强的情况；作者自己使用 60。
- 只影响自行发送 HD 震动的游戏。经 macOS 驱动发出的震动已单独调校，不受影响。

从 5.9.15 或更早版本升级时，请同时查看 [v5.10.1 的说明](release-v5.10.1.md)：该版本修复了玩久后不流畅，
重做了 HD 震动，并移除了 Manager 控制通道。

## 验证状态

- 项目作者在 macOS 上实机使用，确认手感；主机测试与 ASan / UBSan 检查通过。
- 未验证：长时间游玩、睡眠唤醒、Windows。体感和 GL、GR、C 键不转发。

## 下载与升级

- `*-n16r8-firmware.zip`：固件，仅适用于 16 MB Flash、8 MB Octal PSRAM 的 ESP32-S3，按包内说明烧录。
- `*-source.zip`：源码。`SHA256SUMS`：校验值。

使用相同分区布局升级会保留已有设置，不需要全片擦除。检查细节见[审查记录](release-audit-v5.10.2.md)。

## English summary

Adds `rumble high <10–200>` to set the strength of the high rumble band alone (default 100, saved). It
applies to games that send their own HD rumble; effects from the macOS driver are tuned separately.
Used by the owner on macOS; long sessions, sleep / wake and Windows are not verified. For ESP32-S3
N16R8 only.
