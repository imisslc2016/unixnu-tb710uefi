# 固定 A 槽的启动目标

ABL 载入 `boot_a` 后，Mu BootShim 将 3 MiB 固件送到 `0xA7100000`，保留 `x0` 的设备树指针。驻留加载器只接受内置 UFS LUN0 的 GPT EFI 系统分区。外置菜单与固件的系统和内存规格应一致。

- **Android** 使用原厂 Image。固件记录本次 ABL 提供的 DTB 和 initrd 范围。菜单在 `0x90000000` 预留 36 MiB，检查文件长度、ARM64 魔数和入口指令。驻留加载器再次检查地址、边界与 CRC，结束 UEFI 启动服务，清理缓存并跳到 `0x90000004`。支持上游 0x21FBA00 字节和 ZUXOS 470 0x21C9A00 字节两种已知文件布局。部署仍需核对本机的匹配备份。
- **macOS** 由 UniXNU 读取同一分区的默认 XNU 条目并调用 DarwinBoot。新载体支持 32 MiB 映射对齐。不能把 16 KiB 内核直接放回旧 2 MiB 对齐载体。
- **Linux** 通过同一分区的 ARM64 GRUB 启动。仅此构建在找不到菜单时尝试 `BOOTAA64.EFI`。

## 维护入口

| 项目 | 串口命令 | 行为 |
| --- | --- | --- |
| 诊断 | `diag`、`slot` | 查看槽位和硬件，只读 LUN4 |
| Fastbootd | `fastbootd` | 向 LUN0 的 misc BCB 写入 `boot-fastboot`，冷复位 |
| 引导器 Fastboot | `fastboot`、`bootloader` | 请求 `bootonce-bootloader` 和 PMIC 重启模式 |
| EDL | `edl`、`9008` | 请求下载模式并重启 |

固件菜单没有切槽入口。显式维护命令独立于日常双系统选择。旧的 A/B 维护流程见[历史文档](https://github.com/limingerf/unixnu-tb710uefi/blob/76d7a530c90ce948c91e8deb050ccaf1cfb53942/docs/BOOT_TARGETS.md)。
