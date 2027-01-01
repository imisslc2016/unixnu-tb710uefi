# 旧双槽（A/B 切槽）实测补充：A = UEFI / B = Android 往返可用性

> 适用对象：`0b309aa`（单槽 + ESP 重构）**之前**的旧 `main`——即仍使用 A/B 切槽 +
> `Android/ksu-module` 回票的版本。当前的「单槽 + ESP 全内核」`main` 不涉及本文机制。
>
> 实测设备：TB710FU（8 GiB，SM8650Q-AB），Android 16 / ZUXOS_1.5.04.392
> （slot `_b`，SukiSU v4.2.1 LKM / KMI android14-6.1），macOS（UniXNU 移植）。

## 0. 结论摘要

- 与 README 中「A 槽写 UEFI 后选安卓切到 B 槽会直接黑屏」的结论不同：本次实测在
  **A 槽 = UEFI 三件套、B 槽 = 完整原厂 Android 五件套**的配对下，菜单「启动安卓」
  切槽到 B 后能正常启动 Android 16 并进桌面（`sys.boot_completed=1`、
  `ro.boot.slot_suffix=_b`）。
- 关键不在槽位先后，而在**两个槽的镜像是否各自配套**。本次遇到的红屏、FastBoot
  循环，全部由 B 槽镜像不配套 / AVB 校验失败引起（§3），与「A 槽放了 UEFI」无关。
- 安卓侧回程可直接用旧 main 的 `Android/ksu-module`；无 `bootctl` 二进制时，模块会
  fallback 到 AIDL boot HAL 的 `service call`（§4）。另外实测发现模块的 `service.sh`
  曾因 **CRLF 换行符**导致开机后未切槽，转成 LF 后恢复正常（§4.3）。
- 全程 **Bootloader 保持 locked**（`flash.locked=1`、`verifiedbootstate=green`），未解锁、
  未抹 userdata：UEFI/macOS 与 SukiSU LKM root 都靠设备自带的 **AVB testkey 链**重签，
  双系统切槽走 GPT / boot HAL / EDL，不依赖 locked 下不可用的 `fastboot flash` /
  `set_active`（§5、§6）。
- 本文仅为旧双槽布局的可用配置与排错清单；今天的单槽方案是工程简化，两者不冲突。

## 1. 实测槽位布局

| 槽 / LUN | 分区 | 内容 |
|---|---|---|
| A（slot 0） | `boot_a` / `vendor_boot_a` / `vbmeta_a` | 旧双槽 UniXNU UEFI（Android boot v4 包装）+ 配套 vbmeta |
| B（slot 1） | `boot_b` / `vendor_boot_b` / `vbmeta_b` / `dtbo_b` / `init_boot_b` | 原厂 Android 16 五件套（`init_boot_b` 打 SukiSU 补丁，`vbmeta_b` 用 testkey 重签） |
| LUN0 | `userdata` | 128.00 GiB（Android `/data`） |
| LUN0 | `unixnu` | 86.71 GiB：macOS 根镜像 16.42 GiB + Data 虚拟盘（`scratch-data.img`）上限 64 GiB + 余量 |
| LUN0 | `super` | 19 GiB（Android 动态分区） |
| LUN4 | 引导分区（73 个 A/B 项 + `esp`） | `boot` 96 MiB / `vendor_boot` 96 MiB / `dtbo` 24 MiB / `init_boot` **8 MiB** / `vbmeta` 64 KiB，3026 个 4K 扇区对齐 |

说明：

- A/B 方向可以互换（出厂是 A = Android、B = UEFI）。切槽规则只认「当前槽 ↔ 对侧槽」，
  不依赖绝对槽号。
- 各引导分区大小（LUN4，4 KiB 扇区）：`boot` 24576 扇区、`vendor_boot` 24576 扇区、
  `dtbo` 6144 扇区、`init_boot` **2048 扇区 = 8 MiB**、`vbmeta` 16 扇区。

## 2. 切槽规则（与 `Tb710fuBootSlotLib.c` 一致）

- LUN4 GPT 条目 `Attributes`（条目偏移 48 起 8 字节）的 **byte6**（`(attr >> 48) & 0xFF`）：
  - `boot_a` / `boot_b`：活动槽 `0x3F`（P3、A1、T7、S0、U0），对侧 `0x3A`（P2、A0、T7）；
  - 其余 `_a` / `_b` 分区：活动槽 `0x04`（active=1），对侧 `0x00`。
  - 位含义：bit0-1 priority，bit2 active，bit3-5 tries，bit6 successful，bit7 unbootable。
- `_a` / `_b` 对应分区的 **TypeGUID 互换**（活动槽用 Qcom Active GUID，对侧用 Inactive GUID）。
- 清 LUN0 `misc` 前 832 字节的 BCB。
- UFS `bBootLunEn`：`boot_lun = 1` 对应 A 槽，`= 2` 对应 B 槽（Firehose `setbootablestoragedrive`）。
- 改完 GPT 条目必须重算 **entries CRC** 与 **header CRC**，主、备 GPT 都写，再整段回读比对。

## 3. 实测故障与修复

### 3.1 红屏 `Your device is corrupt. It can't be trusted and will not boot`

**现象**：显示红字损坏提示，无法进入 Android。

**根因（本例）**：B 槽五件套不配套——设备上的 `init_boot_b` 是 SukiSU 补丁版，而写回的
`vbmeta_b` 是原厂备份，AVB 校验的 `init_boot` 摘要对不上。此外在一次修复中误按
512 B 扇区计算长度，只写回了前 1 MiB（正确应为 8 MiB），同样校验失败。

**修复要点**：

1. LUN4 所有读写都按 **4096 B 扇区**换算长度；`init_boot_b` = 2048 扇区 = 8 MiB。
   写完必须回读整段做 sha256 比对。
2. 改了 `init_boot` 就**必须配套重签 `vbmeta`**（SukiSU LKM 补丁 + testkey `vbmeta`），
   五件套一起换；不能「原厂 vbmeta + 补丁 init_boot」。
3. 补丁内核版本要与设备 `uname -r` 匹配（本例 `6.1.112-android14-11`，
   KMI `android14-6.1`，SukiSU v4.2.1 LKM）。

### 3.2 FastBoot 循环（`slot-unbootable:b: yes`）

**现象**：连续 AVB 启动失败后落入 bootloader fastboot（`fastboot getvar is-userspace`
为 `no`），且 `slot-unbootable:b: yes`。

**原因**：ABL 在多次失败后把 `boot_b` 的 attr byte6 写成 `0xF7`（`unbootable=1`），
之后直接拒绝从 B 启动。locked 状态下 `fastboot --set-active` / `set_active` 被拒，
不能靠 fastboot 修。

**修复（EDL / Firehose，或可进 UEFI 菜单时用「重设槽位」）**：

1. 读 LUN4 主 GPT，把 `boot_b` 的 attr byte6 写回 `0x3F`（同时确认 `boot_a` 为 `0x3A`，
   其余 `_a/_b` 保持 `0x04` / `0x00`）；
2. 重算 entries CRC 与 header CRC，写回主、备 GPT，回读校验；
3. 清 LUN0 `misc` 前 832 字节 BCB；
4. `setbootablestoragedrive 2`（`boot_lun = B`）；
5. `power_reset`。重启后正常进入 Android。

> 若 B 槽 `unbootable` 导致 ABL 直接落 fastboot、进不了 UEFI 菜单，则只能走 9008 EDL；
> 不要在 locked fastboot 里硬试 `set_active`。

### 3.3 修复后的验收状态

`sys.boot_completed=1`、`ro.boot.slot_suffix=_b`、Android 16 / ZUXOS_1.5.04.392；
随后安装 SukiSU v4.2.1 补丁包（`init_boot_b` + testkey `vbmeta_b`，回读 sha256 一致）
后同样能正常启动。

## 4. 安卓侧回程：回票模块与 AIDL boot HAL

### 4.1 安装 `Android/ksu-module`

- 模块（`unixnu_tb710fu_slotarm`）在 KernelSU 管理器里安装时，`customize.sh` 会立即调用
  boot HAL 把活动槽设到对侧（UEFI）槽；重启即进入 UEFI 菜单。
- 实测安装日志（`/data/local/tmp/unixnu_slotarm.log`）：

  ```
  customize: getCurrentSlot(tx1) => Result: Parcel( 00000000 00000001 '........')
  customize: setActive(0)(tx9) => Result: Parcel( 00000000 '....')
  customize: getCurrentSlot after => Result: Parcel( 00000000 00000000 '........')
  ```

### 4.2 不需要 `bootctl`：AIDL `IBootControl` 直接 `service call`

Android 14+ 的 boot HAL 是 AIDL `android.hardware.boot.IBootControl/default`，
即使模块没带 `bootctl` 二进制也能用系统自带的 `service` 调用：

| 动作 | 命令 | 返回 |
|---|---|---|
| 读当前槽 | `service call android.hardware.boot.IBootControl/default 1` | `Result: Parcel( 00000000 00000001 '........')`，第二个 int 为当前槽（0=a，1=b） |
| 设活动槽 | `service call android.hardware.boot.IBootControl/default 9 i32 0` | `Result: Parcel( 00000000 '....')` |

- 返回首字段 `00000000` 表示成功，`00000001` 为当前槽号。
- 本次实测在 `adb shell`（普通 shell 权限）下直接调用成功；不同 ROM 的 SELinux 策略可能
  不同，模块内以 root 运行更稳。
- 旧 main 的 `Android/ksu-module/service.sh` 已内置该 fallback，`./build.sh` 不传
  `bootctl` 也能打包。

### 4.3 实测注意点：模块 `service.sh` 未自动切槽 → 根因是 CRLF 换行符

装好模块并由 UEFI 菜单再次进入 Android 后，`/data/local/tmp/unixnu_slotarm.log`
**没有**出现开机后 `切换活动槽` 的记录，活动槽仍停留在 B。当时先手动
`service call … 9 i32 0` 一次恢复闭环；后续在设备上用 `sh -x` 调试定位到真正原因：

- `/data/adb/modules/unixnu_tb710fu_slotarm/service.sh`（以及 `action.sh`）在 Windows 上
  编辑/打包时被写成了 **CRLF（`\r\n`）**。KernelSU 日志里能看到
  `ksud::module: exec …/service.sh`，但 Android 的 mksh 解析到 `case … in` 时直接报
  `syntax error: unexpected 'in'`，变量末尾还带 `\r`（`MODDIR=…\r`），脚本**没有被真正执行**。
- `customize.sh` 恰好是 LF，所以安装时那一次切槽是正常的，掩盖了这个问题。
- 修复：设备端 `tr -d '\r' < f > f.lf && mv f.lf f`（`service.sh` / `action.sh` /
  `module.prop`，保持 755），再手动跑 `sh service.sh`，日志出现
  `切换活动槽：_b -> _a (slot 0)` / `完成，下次重启进入 UEFI 菜单`，boot HAL 回读为 0。
- 打包提醒：**模块 zip 里所有 `.sh` 必须是 LF**；Windows 上重新打包前先检查
  `\r\n`（否则不只是切槽，脚本里的校验、等待逻辑全都不会生效）。

## 5. 免解锁刷入 macOS（Bootloader 全程 locked + AVB testkey 链）

本次刷入 UniXNU UEFI / macOS **没有解锁 Bootloader、没有抹 userdata**，刷完后
`getprop ro.boot.flash.locked` 仍为 `1`、`ro.boot.verifiedbootstate` 为 `green`。原理不是
关闭校验，而是让自定义镜像落进设备原有的 AVB 信任链里：

- **设备自带的信任根是 AOSP testkey**：原厂 `vbmeta_a` / `vbmeta_b` 的签名公钥 SHA-1 为
  `2597c218aae470a130f61162feaae70afd97f011`（SHA256_RSA4096，对应公开的 AOSP testkey，
  即 `testkey_rsa4096.pem`），`vbmeta_system` 的链公钥是 `testkey_rsa2048(cdbb7717…)`；
  `vbmeta` 的 `Flags` 为 **0**（正常校验，不是 flags2 关校验）。`boot` 是链分区描述符
  （chain descriptor，Rollback Index Location 3），要求 boot 镜像自身尾部的 AVB footer
  也由同一 testkey 签发。
- **UEFI 包装方式**：UniXNU UEFI 以 Android boot v4 镜像的形式放进 UEFI 槽的
  `boot_*`（同包 boot shim + UEFI FD），用 testkey 执行 `avbtool add_hash_footer`
  生成尾部 AVB（Algorithm `SHA256_RSA4096`、Rollback Index `1736035200`、Flags 0），
  必要时配套重签同槽 `vbmeta_*` 的 hash 描述符（`vendor_boot` / `init_boot` / `dtbo`）；
  `vendor_boot_*` 等按原厂结构保留。锁着的 ABL 验签通过，所以能直接启动。
- **写入通道**：锁定状态下 `fastboot flash` 被拒，全部写入走 **9008 EDL（Firehose）
  直接写 UFS**（loader 是 Qualcomm 签名开发 loader，LUN4 引导分区与 LUN0 `unixnu`
  分区都这样写）；写入后逐段回读 sha256 比对。已进系统时也可用 root `dd`
  （如 SukiSU 下 `dd` 到 `/dev/block/by-name/boot_b`），但首次刷入/救砖仍需 EDL。
- **macOS 侧不是 Android 分区**：`unixnu`（LUN0，86.71 GiB）里放 SHNGROOT 根镜像与
  `scratch-data.img` 虚拟盘，由 UEFI FD + ESP 引导，完全不经过 AVB 对 system/vendor
  的校验；AVB 只校验引导链上的 `boot_*` / `vendor_boot_*` / `vbmeta_*`。
- **红线**：不要把 `vbmeta` 改成 `Flags=2` 去“关校验”（实测会红屏
  `Your device is corrupt`）；必须保持 `Flags=0` 并让 `vbmeta` 的 hash 描述符 /
  chain 与 boot 镜像 footer 同源同 testkey。备份原厂 `vbmeta_*`、`boot_*` 以便回退。

## 6. 免解锁双系统要点（Android + macOS 双槽往返，BL 始终 locked）

在 §5 的 testkey 链基础上，双系统侧**同样不需要解锁**，靠的是「两槽镜像都过 AVB +
切槽走不需要 fastboot 的通道 + Android 侧用 LKM 拿 root」：

1. **两个槽都配套 testkey 签名**：UEFI 槽三件套（`boot`+`vendor_boot`+`vbmeta`）用
   testkey 重签；Android 槽保持原厂五件套（或 SukiSU 补丁 `init_boot` + 配套重签
   `vbmeta`）。任何一侧混刷原厂/补丁 vbmeta 都会红屏（§3.1）。
2. **root 不靠解锁**：SukiSU v4.2.1 **LKM**（KMI `android14-6.1`，内核
   `6.1.112-android14-11`）只改 `init_boot`（2048×4096 = **8 MiB**）的 ramdisk，再用
   testkey 重签 `vbmeta` 的 `init_boot` hash 描述符（保持 Flags=0），SukiSU 管理器识别
   LKM 模式；`getprop ro.boot.flash.locked` 仍为 1。装模块（`unixnu_tb710fu_slotarm`）
   由 KernelSU 开机执行，不依赖 `fastboot`/`adb root`。
3. **切槽不依赖 locked fastboot**：locked 下 `fastboot --set-active` 被拒。去 Android：
   UEFI 菜单「启动安卓」由固件自己改 LUN4 GPT（attr byte6 `0x3F/0x3A/0x04/0x00`、
   TypeGUID 互换、重算 CRC）+ 清 misc BCB + 写 `bBootLunEn`，冷复位；
   回 UEFI 菜单：Android 模块通过 **AIDL boot HAL**
   `service call android.hardware.boot.IBootControl/default 9 i32 <0|1>` 写活动槽
   （实测 locked + shell 权限即可成功），之后任意重启都由 ABL 读到新槽位。
   坏槽/unbootable 时只能 9008 EDL 改 GPT（§3.2、§9）。
4. **userdata 不清**：整个流程未执行 `fastboot flashing unlock` / `erase userdata`，
   Android 侧数据与 OTA 分区保持原样；但要关闭 Android OTA 自动更新，防止更新覆盖
   `init_boot`/`vbmeta` 破坏 testkey 链。
5. **模块脚本必须 LF**：这次踩到的 CRLF 坑（§4.3）会表现为“装了模块但开机从不切槽”，
   排错时先 `sh -x service.sh` 看是否有 `\r` 语法错误。
6. **验收判据**：Android 下 `ro.boot.flash.locked=1`；`ro.boot.verifiedbootstate` 在纯
   原厂镜像为 `green`，刷入 testkey 重签的 `vbmeta`/`init_boot` 后按 AVB 规则可能变为
   `orange`，但只要不红屏、能开机即为链路正常；双向往返各 1 次、各重启 2 次成功即闭环。

## 7. 其他注意事项

- **关闭 Android OTA 自动更新**：系统更新会覆盖 `init_boot` / `vbmeta` 并改动槽位状态。
- 切槽时 `_a/_b` 的 TypeGUID 与 attributes **必须同时改**，只改一个会被 ABL 判为候选不完整。
- 模块驻留生效时，Android 里任何重启（正常、崩溃、长按电源）都会回到 UEFI 菜单；
  想留在 Android 就不要重启。
- macOS 数据盘（`scratch-data.img`）上限设为 64 GiB，低于持久化窗口 70.29 GiB；
  调大前先确认不会超过窗口，否则会出现 Data 挂载失败 / 花屏。
- 显示设置：144 Hz 正常，切 120 Hz 会花屏；不要改系统「显示器缩放」DPI，改前先备份
  `/Library/Preferences` 相关偏好并通过 USB 串口保持连通。

## 8. 实测判据（验收命令）

```sh
adb shell getprop sys.boot_completed            # 1
adb shell getprop ro.boot.slot_suffix          # _b（Android 槽）
adb shell getprop ro.boot.verifiedbootstate    # green（原厂）/ orange（刷 testkey vbmeta 后）
adb shell df -h /data                          # 128G 总量
adb shell service call android.hardware.boot.IBootControl/default 1
```

## 9. 附录：EDL（Firehose）复位槽位属性的关键步骤

> 仅作原理参考；操作需设备进入 9008，并使用与设备匹配的 Firehose loader。

```
1) Firehose: nop / configure（MaxPayloadSizeToTargetInBytes = 1 MiB）
2) 读 LUN4 LBA 1（GPT header），解析 entry_lba / num_entries(128) / entry_size(128)
3) 读 LUN4 entries（按 4096 扇区取整），定位 boot_b / boot_a 条目
4) attr = (attr & ~(0xFF << 48)) | (0x3F << 48)     # boot_b → 活动槽
   attr_a = (attr_a & ~(0xFF << 48)) | (0x3A << 48) # boot_a → 对侧
5) 重算 entries CRC32（header 偏移 88）与 header CRC32（header 偏移 16，计算时该 4 字节置 0）
6) 写回主 entries 与主 header；同样处理备份 GPT（header.alt_lba 指向的 header 及其 entries）
7) 回读并逐字节比对 entries / header
8) 写 LUN0 misc LBA 0 前 832 字节为 0（清 BCB）
9) Firehose: setbootablestoragedrive 2 → power_reset
```
