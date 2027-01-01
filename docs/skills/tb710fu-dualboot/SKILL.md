---
name: tb710fu-dualboot
description: "联想 TB710FU（SM8650Q-AB）A/B 双槽双系统（Android + UniXNU UEFI/macOS）槽位操作与修复：开机菜单选系统、Android 重启回 UEFI 菜单、槽位 unbootable / 红屏 / FastBoot 循环修复、9008 EDL 复位 GPT 属性、AIDL boot HAL（service call，无需 bootctl）切槽、SukiSU LKM / init_boot / vbmeta 配套、免解锁 testkey 重签（刷 macOS/root/双系统）、CRLF 脚本排错、分区布局与容量核对。触发词：TB710FU 双系统、切槽、回 macOS、进安卓、unixnu-slotarm / unixnu_tb710fu_slotarm、slot-unbootable、device is corrupt、FastBoot 循环、bootctl、IBootControl、init_boot 8MiB、A/B slot、unixnu、免解锁、testkey、vbmeta Flags、锁 BL 刷 macOS、LKM root。"
---

# TB710FU 双系统（Android ↔ UniXNU UEFI/macOS）槽位技能

适用于联想 TB710FU（小新 Pad Pro GT，SM8650Q-AB，8 GiB）旧「双槽 A/B 切槽 + 安卓侧回票模块」方案：
开机 UEFI 菜单选系统、Android 重启回菜单、槽位/AVB 故障修复。单槽 ESP 版固件不涉及槽位操作，勿套用。

本机实测环境：Android 16 / ZUXOS_1.5.04.392（slot `_b`），SukiSU v4.2.1 LKM，macOS（UniXNU 移植），
UFS LUN0 4K 扇区（234.19 GiB）+ LUN4 引导（4 GiB，73 个 A/B 项）。

## 1. 拓扑与分区速查

当前实测布局（A/B 可互换，出二手为 A=Android、B=UEFI）：

| 槽 | 分区 | 内容 |
|---|---|---|
| A（slot 0） | `boot_a` / `vendor_boot_a` / `vbmeta_a` | 旧双槽 UniXNU UEFI（Android boot v4 包装）+ 配套 vbmeta |
| B（slot 1） | `boot_b` / `vendor_boot_b` / `vbmeta_b` / `dtbo_b` / `init_boot_b` | 原厂 Android 五件套（可打 SukiSU LKM 补丁 + testkey vbmeta） |

LUN4 引导分区大小（全部 4 KiB 扇区，**写入长度 = 扇区数 × 4096**）：

| 分区 | 扇区 | 大小 |
|---|---|---|
| `boot_a/b` | 24576 | 96 MiB |
| `vendor_boot_a/b` | 24576 | 96 MiB |
| `dtbo_a/b` | 6144 | 24 MiB |
| `init_boot_a/b` | **2048** | **8 MiB**（不是 1 MiB！） |
| `vbmeta_a/b` | 16 | 64 KiB |

LUN0 空间：`userdata` 128.00 GiB（Android `/data`，可用约 123 GiB）；`unixnu` 86.71 GiB
（macOS 根镜像 16.42 GiB + `scratch-data.img` 虚拟盘上限 64 GiB + 余量；持久化窗口 70.29 GiB，
**不要超过**）；`super` 19 GiB。

> 安卓「设置 / 文件管理器」显示 124GB/256GB 是正常现象：256GB 标称 − 可用 123 GiB(132GB) ≈ 124GB，
> 其中包含了 macOS 的 `unixnu`、`super`、A/B 固件等非 userdata 分区，不是被文件占满。以 `df -h /data` 为准。

## 2. 切槽规则（与 `Tb710fuBootSlotLib.c` 一致）

- LUN4 GPT 条目 `Attributes`（条目偏移 48 起 8 字节）的 **byte6** = `(attr >> 48) & 0xFF`：
  - `boot_a/boot_b`：活动槽 `0x3F`（P3|A1|T7），对侧 `0x3A`（P2|A0|T7）；
  - 其余 `_a/_b`：活动槽 `0x04`（active=1），对侧 `0x00`；
  - 位：bit0-1 priority，bit2 active，bit3-5 tries，bit6 successful，bit7 unbootable。
- 对侧分区的 TypeGUID 互换（Qcom Active/Inactive GUID）。
- 清 LUN0 `misc` 前 832 字节 BCB。
- UFS `bBootLunEn`：`boot_lun = 1` → A 槽，`2` → B 槽（Firehose `setbootablestoragedrive`）。
- 写 GPT 后必须重算 **entries CRC**（header 偏移 88）与 **header CRC**（偏移 16，算前该 4 字节置 0），
  主、备 GPT 都写并整段回读比对。
- 固件菜单有「启动安卓」「重设槽位」（旧双槽固件）；`resetslot` 串口命令仅旧版存在。

## 2.5 免解锁基础（testkey AVB 链 — 刷 macOS / root / 双系统共用）

本机 Bootloader 锁定（`flash.locked=1`）且强制 AVB 校验，但**全程未解锁、未抹 userdata**
就刷入了 UniXNU UEFI/macOS 并拿到 SukiSU root，原理是把自定义镜像纳入设备原有 trust chain：

- **信任根是 AOSP testkey**：原厂 `vbmeta_a/b` 公钥 SHA-1 = `2597c218aae470a130f61162feaae70afd97f011`
  （SHA256_RSA4096，`testkey_rsa4096`）；`vbmeta_system` 链 = `testkey_rsa2048(cdbb7717…)`；
  `vbmeta` **Flags=0**（正常校验）。`boot` 是 chain 分区（rollback loc 3），要求 boot
  镜像尾部 AVB footer 也由同一 testkey 签发。
- **UEFI/macOS 刷入**：UEFI 包成 Android boot v4 镜像（boot shim + FD），用 testkey
  `avbtool add_hash_footer`（SHA256_RSA4096、rollback `1736035200`、Flags 0）重签，
  同槽 `vbmeta` 的 hash 描述符（`vendor_boot` / `init_boot` / `dtbo`）配套；写入走
  **9008 EDL（Firehose）直写 UFS**（锁机下 `fastboot flash` 被拒）；macOS 的
  `unixnu` 分区不在 AVB 校验范围。
- **LKM root**：SukiSU v4.2.1 LKM 只改 `init_boot`（8 MiB）ramdisk，再用 testkey 重签
  `vbmeta` 里 `init_boot` 的 hash 描述符（**保持 Flags=0**，不设 Flags=2）；不解锁 BL。
- **双系统切槽**：不走 locked fastboot（`set_active` 被拒），而是 UEFI 固件自己改 GPT /
  清 BCB / 写 `bBootLunEn`；Android 侧用 AIDL boot HAL `service call … 9 i32 <0|1>`；
  坏槽用 EDL 改 GPT。两槽镜像都必须 testkey 配套，混刷即红屏。
- **红线**：绝不设 `vbmeta Flags=2` 关校验（实测红屏 `device is corrupt`）；`vbmeta` 的
  hash/chain 与镜像 footer 必须同源同 key；`ro.boot.verifiedbootstate` 原厂为 green，
  刷 testkey 重签后可能变 orange，不红屏能开机即正常。

## 3. 标准流程

### A. Android → 重启回 UEFI 菜单 / macOS

1. Android 已装 `unixnu_tb710fu_slotarm` 模块时，正常重启应自动回菜单（模块 `customize.sh`
   安装时、`service.sh` 开机后都会把活动槽设回对侧 UEFI 槽）。**先验证当前活动槽：**
   ```sh
   adb shell service call android.hardware.boot.IBootControl/default 1
   # Result: Parcel( 00000000 00000001 '........') → 第 2 个 int：0=a，1=b
   ```
2. 若活动槽仍指向 Android 自己（例如 B），手动切到 UEFI 槽（本例 A = 0）：
   ```sh
   adb shell service call android.hardware.boot.IBootControl/default 9 i32 0
   # Result: Parcel( 00000000 '....') 表示成功；再跑一次上面的读槽命令确认返回 00000000
   ```
   这一步无需 root、无需 `bootctl`（Android 14+ AIDL `IBootControl`；不同 ROM 的 SELinux 可能限制 shell）。
3. 然后正常重启：`adb reboot`，或平板电源菜单重启。
4. 菜单出现后点 macOS 卡片或不点（等默认倒计时）→ 进 macOS。

> 实测注意：若 `unixnu_slotarm.log` 只有安装时 `customize` 记录、开机后无 `切换活动槽`，先查
> **脚本换行符**：`
`（CRLF）会让 mksh 报 `syntax error: unexpected 'in'`，脚本虽被
> KernelSU exec 但立即失败（`sh -x service.sh` 可见 `$'\r'`）。修复：
> `tr -d '' < f > f.lf && mv f.lf f`（service.sh / action.sh，保持 755）后重跑即可。
> 打包模块 zip 时所有 `.sh` 必须 LF。详见 §4 排错表。

### B. UEFI 菜单 → Android

- 菜单（运行在 UEFI 槽）点「启动安卓」卡片（或串口/物理键对应项）：固件 `DoSlotSwitch()` 改 GPT
  属性 + 清 BCB + `boot_lun`，冷复位→ ABL 从 Android 槽启动。
- X 无法在菜单里直接拉 Android 内核——这是 ABL 的活动槽机制决定的，不要试图“菜单里直接起 Android”。
- 进入 Android 后关闭 OTA 自动更新（会覆盖 root 与槽位）。

### C. 槽位 unbootable / 红屏 / FastBoot 循环（9008 EDL 修复）

症状：红屏 `Your device is corrupt. It can't be trusted and will not boot`，或反复落入
bootloader fastboot（`fastboot getvar is-userspace` = `no`、`slot-unbootable:b: yes`）。
locked 状态下 `fastboot set_active` 被拒；进不了 UEFI 菜单时只能 9008 EDL。

1. 让设备进 9008（关机后按组合键，或 Android 内 `adb reboot edl`；Windows 设备管理器出现
   QDLoader 9008 / COM 口）。确认端口：`python -c "import serial.tools.list_ports as l;print([p.device for p in l.comports()])"`。
2. 上传 loader 停在 firehose：
   ```sh
   python scripts/edl_upload.py
   # loader 路径用环境变量 TB710FU_LOADER 指定（如 xbl_s_devprg_ns.melf，按实际改）
   ```
3. 先 dry-run 看当前属性，再应用：
   ```sh
   python scripts/fix_slot_b_bootable.py            # 打印 boot_a/boot_b attr6
   python scripts/fix_slot_b_bootable.py --apply --reset
   ```
   脚本做：`boot_b` attr6 → `0x3F`；重算 CRC 写主备 GPT 并回读；校验 B 槽五件套 sha 与备份一致；
   清 misc BCB；`setbootablestoragedrive=2`；`power_reset`。
   依赖备份目录 `backups/20261227/lun4/`（可用环境变量 `TB710FU_BAK` 指定），没有就只改属性、
   跳过 sha 校验（修改脚本里 `B_PARTS`/校验段）。
4. 重启后验收（见 §5）。

若只是红屏、还能进 fastboot 但 boot 未标 unbootable：优先检查 AVB 链（§4），别急着改 GPT。

### D. 改/刷 B 槽 Android（SukiSU LKM）

- 五件套必须配套：`boot_b` + `vendor_boot_b` + `dtbo_b` + `init_boot_b` + `vbmeta_b`。
- 改 `init_boot_b`（SukiSU 补丁）必须配套换 testkey 重签的 `vbmeta_b`；不能「原厂 vbmeta + 补丁 init_boot」。
- 内核版本要匹配：`uname -r`（实测 `6.1.112-android14-11`，KMI `android14-6.1`，SukiSU v4.2.1 LKM）。
- **免解锁**：用 `keys/testkey_rsa4096.pem` + `tools/avbtool.py` 重签 `vbmeta` 的 `init_boot`
  hash 描述符，保持 Flags=0；`init_boot.avb` footer 也同 testkey。`vbmeta` 与 `init_boot`
  任一用原厂备份混搭都会红屏。
- **写入长度按 4096 扇区**：`init_boot_b` = 2048 × 4096 = 8 MiB；按 512 算只会写 1 MiB → 红屏。
  写完回读 sha256 与源文件比对。

### E. 模块打包（Android/ksu-module，旧双槽固件）

- 目录：`repo/unixnu-tb710uefi/Android/ksu-module`（仅旧 main 存在；当前单槽 main 已删）。
- `./build.sh` 可不带 `bootctl`：`service.sh` 自带 AIDL `service call` fallback（tx1 / tx9）。
- **打包前检查 LF**：`service.sh` / `action.sh` 若带 `\r\n`，开机执行会因语法错误静默失败
  （本次实测根因）。装完重启验证 `/data/local/tmp/unixnu_slotarm.log` 出现
  `切换活动槽：_b -> _a (slot 0)` / `完成，下次重启进入 UEFI 菜单` 记录。

## 4. 排错表

| 现象 | 根因 | 处理 |
|---|---|---|
| 红屏 `device is corrupt` | AVB：`init_boot_b` 与 `vbmeta_b` 不配套；或写入长度按 512 算只写了 1 MiB；或五件套混刷 | 按 4096 扇区写全 8 MiB `init_boot_b`；vbmeta 配套；回读 sha256；`avbtool.py info_image` 可离线核对摘要 |
| FastBoot 循环 `is-userspace: no`、`slot-unbootable:b: yes` | 连续启动失败后 ABL 写 `boot_b` attr6=`0xF7`（bit7 unbootable） | 9008 EDL 复位 `boot_b` attr6→`0x3F`（§3C）；locked fastboot 不能 `set_active` |
| 菜单选 Android 黑屏/红屏 | B 槽 Android 五件套不配套（非“A 槽放 UEFI”的必然问题） | 核对 B 槽五件套备份 sha 一致；AVB 链齐全即可启动 |
| 安卓重启直接回安卓、不回菜单 | ①模块 `service.sh` 为 CRLF：mksh 报 `syntax error: unexpected 'in'`，KernelSU exec 后立即失败；②或模块未装/未授权 | `sh -x service.sh` 查 `\r`；`tr -d '\r'` 转 LF 后重跑，日志应出现 `切换活动槽：_b -> _a (slot 0)`；急用就 `service call ... 9 i32 0` 手动切槽再重启 |
| 安卓里「124/256」存储占用 | 文件管理器把非 userdata 分区（含 macOS `unixnu` 93GB + super 20GB）算作已用 | 正常，以 `df -h /data`（128G 总、~123G 可用）为准 |
| macOS 数据盘满 / Data 挂载失败/花屏 | Data 虚拟盘超过持久化窗口（70.29 GiB）或 `data-reset` 残留 | 保持 `scratch-data.img` disk_size ≤ 64 GiB、boot-args 用 `data-persist=2` 不用 `data-reset`；重建 Data 用带 `data-reset=1` 镜像单次启动后刷回持久版 |
| 切 120 Hz 花屏 / 改 DPI 黑屏 | 显示时序/偏好问题 | 串口 `python scripts/cdc_cmd.py "bl off"` 关背光，再 `"reboot"`；保持 144 Hz；不要改显示器缩放 DPI |

## 5. 验收命令

```sh
adb devices -l
adb shell getprop sys.boot_completed                  # 1
adb shell getprop ro.boot.slot_suffix                # 当前启动槽，如 _b
adb shell getprop ro.boot.verifiedbootstate          # green（原厂）/ orange（testkey vbmeta）
adb shell uname -r                                   # 6.1.112-android14-11
adb shell df -h /data                                # 128G 总量
adb shell service call android.hardware.boot.IBootControl/default 1   # 当前活动槽 0/1
```

## 6. 脚本资产（scripts/）

| 文件 | 作用 | 备注 |
|---|---|---|
| `fh.py` | Firehose 客户端：`read(lun,lba,n)` / `program_bytes` / `nop` / `configure` / `power_reset` | 依赖 pyserial；9008 端口自动识别 |
| `edl_probe4.py` | 只读 9008 探测（上传 loader → firehose → 读 GPT） | loader 路径 `TB710FU_LOADER` |
| `edl_upload.py` | Sahara 上传 loader 后停在 firehose | 供后续 `fh.py` 脚本复用连接 |
| `fix_slot_b_bootable.py` | 复位 `boot_b` attr6→0x3F、清 BCB、boot_lun=2、reset | 默认 dry-run，`--apply --reset` 才写；备份 `TB710FU_BAK` |
| `cdc_cmd.py` | macOS 侧 USB CDC 串口 shell（`type <text>`、`bl off/on`、`reboot`、`edl`、`ps`、`stat`、`cat`） | 端口 `TB710FU_PORT`，默认 COM12 |

## 7. 红线

- **LUN4 一切都是 4096 字节扇区**：任何长度、LBA 换算按 4096；写完必回读 sha256。
- 不要把 512 字节扇区逻辑套到 UFS LUN4。
- 不要混搭 `boot`/`vendor_boot`/`dtbo`/`init_boot`/`vbmeta` 的不同来源（原厂 ↔ 补丁）。
- 不要在 locked fastboot 下反复 `fastboot flash`/`set_active`；坏槽位走 9008 GPT 复位。
- 不动 `userdata`（除非你就是要清安卓数据），不动 macOS `unixnu` 分区。
- 不要切 120 Hz、不要改 macOS 显示器缩放 DPI（改前先备份偏好并接好 USB 串口）。
- 不要留 `data-reset=1` 在持久镜像里；Android 侧必须关闭 OTA 自动更新。
- **不要设 `vbmeta Flags=2`** 关闭校验（会红屏 `device is corrupt`）；免解锁靠 testkey 重签，不是关校验。
- **模块 `service.sh` / `action.sh` 必须 LF**；Windows 编辑后重新打包前检查 `\r\n`。
- 设备时间显示 2026-02 是 RTC 未同步的正常现象，忽略即可。
