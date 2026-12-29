# 双系统菜单

系统组合由 `TB710FU_OS` 编译参数确定。`MENU.EFI` 先检查固件的系统及 RAM 标识，再从自身所在 ESP 打开文件。键盘、触摸、串口与超时共用所选系统的启动函数。按住任一音量键可取消倒计时。

| 条件 | 菜单行为 |
| --- | --- |
| Linux 版 | 默认指向 `\EFI\BOOT\BOOTAA64.EFI`，缺少 GRUB 时不倒计时 |
| macOS 版 | 默认指向 `\EFI\UniXNU\unixnu.toml` 的 XNU 条目。没有 GRUB 回退 |
| Android | 两版均使用 `\EFI\TB710FU\ANDROID.IMG` 和 ABL 交接的 DTB、initrd |
| 所选系统返回或文件不可用 | 保持菜单，允许选择其他可用操作 |
| 关机充电 | 走独立充电界面，不执行系统倒计时 |

## macOS 的 unixnu.toml

保留本机实际配置。`[boot]` 须有明确的 `default`，例如 `default = "xnu"`。对应 `[[entry]]` 的 `id` 必须匹配，`type = "xnu"`，允许启动，且不需要二次确认。使用 `path = "Payloads/kernel.macho"` 和 `initrd = "Payloads/scratch-data.img"`。`args` 是本机完整的 ASCII 内核命令行，连终止符上限 1024 字节。严禁用示例参数覆盖个人系统的 Data 布局。

`timeout` 为零或负数时保持菜单，正数限制在 3 到 3600 秒。配置解析、默认项或文件检查失败时停止自动启动。`[kits] autoload = false` 适合单一的 TB710FU 引导目录。Linux 版不读取这些设置。

## 插电启动

普通重启、明确的电源键开机或 ABL 正常启动标志可以覆盖遗留的充电开机原因。菜单检查设备树的启动参数及带校验的 Android bootconfig。充电标志优先，冲突、未知或无效输入不会被当作明确的正常启动。在关机充电界面按音量键或长按电源约 2 秒可进入菜单，退出充电界面后不自动倒计时。A 槽待确认时的行为见[试启动与确认](BOOT_TARGETS.md#试启动与确认)。

## 串口

`boot` 执行编译选定的第二系统。macOS 版还接受 `macos`、`xnu`，Linux 版接受 `linux`。`android` 进入安卓交接。`slot` 和 `diag` 为只读诊断。维护命令见[启动目标](BOOT_TARGETS.md)。

旧的固件配置菜单记录见[上游原文](https://github.com/limingerf/unixnu-tb710uefi/blob/76d7a530c90ce948c91e8deb050ccaf1cfb53942/docs/MENU_CONFIG.md)。
