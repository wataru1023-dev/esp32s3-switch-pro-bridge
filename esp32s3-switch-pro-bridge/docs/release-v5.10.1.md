# v5.10.1 — 卡顿修复与 HD 震动重做

## 更新内容

- **修复玩久后不流畅**：手柄输入到达后立即转发，不再漏掉部分操作；发送震动不再堵住输入。
- **重做 HD 震动**：正确换算两代手柄的音高和强度。旧版把 160 / 320 Hz 发成了约 16 / 63 Hz。
- **低沉与尖细可以分清**：macOS 驱动对两者固定使用 175 Hz 和 186 Hz，几乎没有差别。
  固件现在把低沉震动改为 60 Hz 播放。自行指定音高的程序不受影响。
- **震动强度可调**：串口命令 `rumble strength <10–200>`，默认 100，重启后保留。
- **自动恢复**：连接卡住或输入中断时自动重连。
- **精简代码**：源码约减少一半。

## 不兼容变更

移除 USB vendor 接口、Manager 控制通道，以及 `raw debug`、`start`、`stop` 命令。

## 验证状态

- 项目作者在 macOS 上实机使用，未再出现卡顿，震动的音高和力度由作者对照 Switch 2 选定。
- 主机测试与 AddressSanitizer / UndefinedBehaviorSanitizer 检查通过。
- 未验证：长时间游玩、睡眠唤醒、Windows。体感和 GL、GR、C 键不转发。

## 下载与升级

- `*-n16r8-firmware.zip`：固件，仅适用于 16 MB Flash、8 MB Octal PSRAM 的 ESP32-S3，按包内说明烧录。
- `*-source.zip`：源码。`SHA256SUMS`：校验值。

使用相同分区布局升级会保留已有设置，不需要全片擦除。检查细节见[审查记录](release-audit-v5.10.1.md)。

## English summary

Fixes uneven input during longer sessions and reworks HD rumble: pitch and loudness are now converted
between the two controller formats, and dull macOS effects play at 60 Hz so they differ from sharp
ones. Adds `rumble strength`, reconnects stalled links and halves the source. Removes the USB vendor
interface, the Manager channel and the `raw debug`, `start` and `stop` commands. Used by the owner on
macOS; long sessions, sleep / wake and Windows are not verified. For ESP32-S3 N16R8 only.
