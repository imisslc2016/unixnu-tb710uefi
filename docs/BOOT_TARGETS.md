# 固定 A 槽的启动目标

ABL 载入 `boot_a` 后，Mu BootShim 将 3 MiB 固件送到 `0xA7100000`，保留 `x0` 的设备树指针。驻留加载器只接受内置 UFS LUN0 的 GPT EFI 系统分区。外置菜单与固件的系统和内存规格应一致。

- **Android** 直接交接 ESP 上的 ARM64 Image。可使用匹配本机启动分区的原厂、第三方或经 Root 工具修改的内核。见[更换内核](../README.md#更换-android-内核)。
- **macOS** 由菜单启动同一 ESP 中的 `TBMEM.EFI`。它核对本次 ABL 提供的内存范围，通过私有 DarwinBoot 回调加载预链接内核。见[动态内存交接](MACOS_MEMORY.md)。16 KiB 内核保持 32 MiB 映射对齐。
- **Linux** 通过同一分区的 ARM64 GRUB 启动。仅此构建在找不到菜单时尝试 `BOOTAA64.EFI`。

## Android 内核交接

`boot_a` 存放第一级 UEFI。菜单从 `EFI/TB710FU/ANDROID.IMG` 读取已解压的内核。打包时通过 `--android-kernel` 提供的 [Android boot 容器](https://source.android.com/docs/core/architecture/bootloader/boot-image-header)只作为内核来源。第一级模板仍需使用本机 v4 备份，ramdisk 独立且模板无附加 GKI 签名。

1. 菜单读取 [ARM64 Image 头](https://docs.kernel.org/arch/arm64/booting.html)的 64 字节，检查魔数和 `code0` 或 `code1` 中的直接跳转 `B`。跳转目标必须在头部之后，文件中应有完整的目标指令。重新编译改变文件长度或分支距离时，无需修改代码。
2. 从 `0x90000000` 起，按文件长度、头部 `image_size` 和旧固件兼容范围 36 MiB 三者的最大值向上取整到 4 KiB。上界是 `RAM_Low0` 末尾 `0x9B000000`，理论最多 176 MiB。实际可用大小取决于连续空闲页和 ABL 交接缓冲区。分配失败、读不全或与 DTB、initrd 重叠时返回菜单。
3. 驻留加载器复核入口、范围、DTB 结构及 DTB 和 initrd 的 CRC，退出启动服务后清理缓存并跳转。旧菜单仍可向新版加载器提交原来的 32 字节请求。新版菜单遇到旧加载器时仅使用 `+4` 入口，并补做超过 36 MiB 部分的缓存写回。`+0` 入口需要同时更新驻留加载器。

镜像结构通过检查只表示可以尝试交接。内核本身仍须支持 TB710FU、当前加载地址及配套的 `vendor_boot_a`、`init_boot_a`、`dtbo_a` 和厂商模块。菜单不鉴别 Root 管理器，也不负责复现来源系统的完整启动链。

## 试启动与确认

`boot_a` 和 `boot_b` 的 GPT 属性第 51 到 53 位是 ABL 的试启动计数，范围为 0 到 7。第 54 位表示已确认，第 55 位表示不可启动。已确认且可启动的槽可以保留非零或零计数，正常启动不扣次数。系统信息页仅在尚未确认时显示计数，串口 `slot` 和 `diag` 会另列原始值。计数由 ABL 在进入菜单前管理。

更新槽内分区或使用 `fastboot set_active` 可能清除成功标志。若 LUN4 主 GPT 校验通过且唯一的 `boot_a` 显示 A 槽活动但未确认，菜单暂停自动倒计时。请手动选择 Android 并等系统完成启动确认。手动引导其他系统仍可用，但无法代替 Android 的确认。若计数为 0，当前这次进菜单可能已是最后一次机会，避免再次重启。无法可靠读取状态时显示未知并保留既有启动行为。

根据 [Android A/B 启动规则](https://source.android.com/docs/core/architecture/bootloader/updating)，下次选槽时若仍未确认且计数已耗尽，ABL 会将该槽标记为不可启动并寻找已成功、可启动的另一槽。没有合适的槽时可能进入恢复环境或报错。切换 ESP 菜单里的系统不会切换 A/B。请勿通过反复激活槽、预写成功标志或刷新 GPT 计数处理启动失败。

## 维护入口

| 项目 | 串口命令 | 行为 |
| --- | --- | --- |
| 诊断 | `diag`、`slot` | 查看槽位和硬件，只读 LUN4 |
| Fastbootd | `fastbootd` | 检查 ABL 的 DTB 和 ESP 内核文件是否存在，向 LUN0 的 misc BCB 写入 `boot-fastboot` 后冷复位。此操作不执行内核入口检查 |
| 引导器 Fastboot | `fastboot`、`bootloader` | 请求 `bootonce-bootloader` 和 PMIC 重启模式 |
| EDL | `edl`、`9008` | 请求下载模式并重启 |

固件菜单没有切槽入口。显式维护命令独立于日常双系统选择。旧的 A/B 维护流程见[历史文档](https://github.com/limingerf/unixnu-tb710uefi/blob/76d7a530c90ce948c91e8deb050ccaf1cfb53942/docs/BOOT_TARGETS.md)。
