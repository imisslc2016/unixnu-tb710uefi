# unixnu-tb710uefi — 单槽 + ESP 全内核引导（Rayalexs/tb710uefi）

联想 **TB710FU**（小新 Pad Pro GT，SM8650Q-AB / pineapple / topaz）的 **UEFI 固件**。
本分支 fork 自 [limingerf/unixnu-tb710uefi](https://github.com/limingerf/unixnu-tb710uefi)
（`4c8a60c`），基于 [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
的 EDK2 基座，但**已把上游的「A/B 双槽切换 + KernelSU 模块回票」整套工作机制替换为
「单槽常驻 + 引导内核全放 ESP + 纯 UEFI 关机 PD 快充 + 免解锁 AVB 链」**。

> 权威机制说明与内存握手地址见 [`docs/SINGLE-SLOT-ESP-BOOT.md`](docs/SINGLE-SLOT-ESP-BOOT.md)。
> `feat/single-slot-esp-boot` 分支已在 TB710FU（8 GiB，仅 A 槽可启动、Bootloader 上锁）
> 真机完成 **Android / Linux / 关机 PD 快充** 三条路径端到端验证。

## 与旧 `main` 的机制差异

| 维度 | 旧 `main` | 本分支（已删除切槽） |
|---|---|---|
| 启动槽 | `boot_b` 固件 ↔ `boot_a` 安卓来回切槽 | **始终 A 槽启动**，不切槽、不碰 GPT / `bBootLunEn` |
| 选系统 | `DoSlotSwitch()` 改 TypeGUID + `bBootLunEn` + 冷复位 | **直接内存交棒**：同一次启动内跳内核入口，无重启 |
| 安卓侧 | KernelSU 模块 `Android/ksu-module` 回票 | **已删除该模块，不需要任何安卓侧组件** |
| 切槽代码 | `Tb710fuSlotDxe`、`Tb710fuSlotSetActive()`、`resetslot` 菜单/串口、UFS `SetBootLun` | **全部删除**；`Tb710fuBootSlotLib` 只保留只读查询与 misc BCB 写入 |
| `boot_a` | 安卓内核在 `boot_a`，UEFI FD 在 `boot_b` | **只放第一级引导**（4 KiB 占位 + 112 B Shim + 3 MiB FD，gzip 15.2→1.23 MiB，AVB 基线不变） |
| 内核/菜单 | 各自随 `boot_a`/`boot_b` 刷写 | **全部放 ESP**：`ANDROID.IMG`、`MENU.EFI`、GRUB、Arch 内核/initrd/DTB；改菜单只换 ESP 文件 |
| 关机充电 | 依赖 ABL / 安卓 charger | **第一级引导接管**：SDAM PON 判据 + ADSP 自主 PD 协商，纯 UEFI 35–38 W 快充 |
| Bootloader | 需解锁或改 vbmeta | **全程上锁免解锁**：沿用 testkey AVB 链重签 `boot_a` |

**改动原因**：本机硬前提只能从 A 槽启动，上游双槽机制在 A 槽写 UEFI 后选安卓切到 B 槽会直接黑屏；
且双槽闭环依赖安卓侧回票模块。本分支把「选哪个系统」从分区表写操作降级为内存中的内核加载与交棒。

## 工作状态

| 项目 | 状态 |
|---|---|
| 两段式引导（112 B `SamePkgBootShim` + 3 MiB 第一级 FD @ `0xA7100000`） | ✅ **实机验证**：4 字节 `ldr/str` 拷贝（Shim 槽仅 4 B 对齐），保留 ABL `x0=DTB` / `x30` |
| ESP 外置菜单 `MENU.EFI`（3 s 倒计时中文菜单，SDF 抗锯齿中文字库） | ✅ **实机验证**：日常更新只需替换 `\EFI\TB710FU\MENU.EFI` |
| 原厂安卓从 ESP 直接交棒（`\EFI\TB710FU\ANDROID.IMG` → `0x90000000`） | ✅ **实机验证**：ADB 在线；位置无关 ARM64 Image，不切槽、不重启、不碰 GPT |
| Linux 从 ESP GRUB 启动（`\EFI\BOOT\BOOTAA64.EFI` → Arch 内核/initrd/DTB） | ✅ **实机验证**：GRUB `timeout=0` 隐藏菜单，默认 3 s 超时进 Arch |
| 纯 UEFI 关机 PD 快充（SDAM_5/6 PON 判据 + ADSP PIL/QMP/SMP2P/GLINK 自主 PD 协商） | ✅ **实机验证**：无需 Linux/initramfs，外接表实测 **35–48 W**；粗体电量数字按已标定输入功率能量积分至 80% 充电上限 + 闪电与粗体 `PD`；长按电源 2 s 回菜单、VBAT 门控拔电 4 s 自动关机；交棒安卓时等长中和 `androidboot.mode=charger` |
| 免解锁 AVB testkey 链（锁 BL 更新 `boot_a`） | ✅ **实机验证**：`unlocked:no` / `flash.locked=1` / `verifiedbootstate=green` |
| 显示（复用 ABL 扫描输出发布 GOP，3200×2000 / 32bpp，静默启动） | ✅ **实机验证** |
| 电池（PMK8550 `SID 0` + PM8550B `SID 7`；ADC5 EOC 清除 + 二次转换丢弃首次） | ✅ **实机验证**：电量基线取 ESP `battery.cap`，充电中用已标定的 `Info.PowerMw` 做能量积分；不显示假瓦数（UI 仅显示电量与 `PD`） |
| 触控（NT36532 轮询，TLMM GPIO Bit-Bang SPI4 + 内置 FV 固件兜底） | ✅ 内置 `novatek_nt36532_fw.bin` |
| 面板电源 / 背光（i2c6：AW37504 + SY7758 探测） | ✅ **实机验证** |
| 按键（SPMI 采样 + SimpleTextIn/InputEx） | ✅ **实机验证** |
| UFS LUN 4（自写 UFSHCI + SMMU `SID 0x60` + WLUN `0xD0` 唤醒） | ✅ 发布 `DevicePath` + `BlockIo`，支撑 ESP SimpleFileSystem 与 misc BCB；只读 `bBootLunEn` 诊断 |
| USB CDC-ACM 串口（`VID 0x1209 / PID 0x0001`，`TB710FUUEFI001`） | ✅ **实机验证**：`diag` 输出 ABL 交接现场，`boot`/`android` 等命令 |
| 一键进入 EDL 9008（SCM `0x01FD9000` bit 0 + PSCI） | ✅ **实机验证** |

## 引导链

```
上电 → XBL → ABL 加载 boot_a（Android boot v4 / AVB testkey 链）
  → BaseImage BL → 112B SamePkgBootShim（4 字节拷贝 3MiB FD 到 0xA7100000）
  → 第一级 FD: Tb710fuMenuLauncher（BDS PcdBootManagerMenuFile 自动执行）
      ├─ SDAM_5/6 PON 判关机充电 → 0x81CE4500 标志 → ESP MENU.EFI 充电 UI
      │    └─ Tb710fuAdspPil.c: RPMH 五票 → AOSS QMP → QSEE PAS → SMEM/SMP2P → GLINK INTENT_REUSE
      │       → ADSP 自主拉起 charger_pd 完成 Type-C/PD 协商（35–38W，无 Linux/initramfs）
      ├─ 加载 \EFI\TB710FU\MENU.EFI（3s 中文菜单）
      │    ├─ Linux → \EFI\BOOT\BOOTAA64.EFI (GRUB) → Arch 内核/initrd/DTB (ESP)
      │    └─ Android → \EFI\TB710FU\ANDROID.IMG → 0x90000000 → 写 0x81CE4400 请求 → 返回第一级 FD
      └─ LaunchAndroidFromRequest: 中和 charger bootargs + cache clean + ArmDisableMmu → 跳 0x90000004
```

- **免解锁原理**：`vbmeta_a` 的 `boot` 链公钥为 testkey RSA4096 SHA-1 `2597c218…`；
  `pack_boot_a_esp_android.py` 继承设备 AVB 基线（`SHA256_RSA4096`、salt `b344ddc1…`、
  rollback `1736035200`、三条 prop）用同一 testkey 重签 `boot_a`，锁着的 ABL 验签通过。
  详见 `docs/SINGLE-SLOT-ESP-BOOT.md` §8。
- **关机 PD 快充要点**：电量基线取 ESP `\EFI\TB710FU\battery.cap`（QBG 真值）；`VBAT > BaseMv + 60mV`
  且连续 3 次 500 ms 采样确认充电后，按已标定的 `Info.PowerMw`（约为外接表 0.81×）做能量积分
  （`PmW × 1.09 × 500ms × 100 / 3600000 / 34100mWh`，88% 效率、8860 mAh × 3.85 V，上限 80%、
  每 1% 重绘）；`GetInfo()` 失败时保持最后有效功率且显示门控 `HasBase || HasBattery`，
  全程零 SDAM 写入（避免与 PBS/ADSP 的 PD 协商争用）。不显示假功率数字，
  仅在 `VBAT >= BaseMv + 90mV` 推断为 PD 快充时于闪电右侧显示粗体 `PD`；
  UEFI 阶段 SID7 充电器寄存器全不可读、ADSP QRTR 无回应，不存在直接 VBUS/IIN 遥测源；
  `PD_*` 测试接口仅在生产态函数首部早返回关闭，源码全保留。
- **Recovery 与切槽已废止**：`ACTION_RECOVERY` 返回 `EFI_UNSUPPORTED`，`resetslot` 返回
  `resetslot: retired (single-slot ESP boot)`，工具页原「重设 A/B 槽位」卡片标记「已移除」。

## ESP 文件布局

| ESP 路径 | 用途 |
|---|---|
| `\EFI\TB710FU\MENU.EFI` | 独立中文菜单 + 关机充电 UI（日常改菜单只换此文件） |
| `\EFI\TB710FU\ANDROID.IMG` | 原厂 ARM64 Image（约 35.6 MiB，从自有设备生产 `boot_a` 提取） |
| `\EFI\BOOT\BOOTAA64.EFI` | GRUB（`timeout=0` + `timeout_style=hidden`），加载 Arch 内核/initrd/DTB |
| `\EFI\TB710FU\battery.cap` | Arch `tb-battery-esp.service` 写入的 QBG 电量/电压真值，作为 UEFI 关机充电 UI 基线 |
| `\EFI\TB710FU\tb-charger.cpio.gz` 等 | Linux 充电 UI 相关文件 |

## 目录

```
Platform/Lenovo/tb710fuPkg/       包本体（DSC/FDF/DEC、驱动、菜单、字库、触控固件）
  Applications/Tb710fuMenu/        ESP 外置中文菜单 + 16 字形粗体 SDF 字库 + 关机 PD 充电 UI
                                   + Tb710fuAdspPil.c（ADSP PIL/QMP/SMP2P/GLINK PD 链）+ AndroidHandoff.S
  Applications/Tb710fuMenuLauncher/ boot_a 第一级加载器（ESP MENU.EFI / 安卓交棒 / 关机充电判据）
  Drivers/Tb710fuHandoffDxe/       ABL DTB/initrd/KPMF 现场诊断
  Drivers/                         Display / Touch / KeyInput / Battery / Ufs / Cdc
  Library/Tb710fuBootSlotLib/      只读槽位查询 + misc BCB 写入（无切槽写路径）
  SamePkgBootShim.S/.bin           112B 4 字节拷贝 Shim
  pack_boot_a_esp_android.py       boot_a 单槽第一级引导打包 + AVB 重签
docs/SINGLE-SLOT-ESP-BOOT.md       单槽 / ESP 全内核 / 关机充电 / 免解锁机制详解
Scripts/                           构建、4bpp 中文字库与 16 字形 SDF 字库生成（gen_font_sdf.py）
```

上游的 `Android/ksu-module/`、`Drivers/Tb710fuSlotDxe/` 已在本分支删除。

## 构建

依赖 Mu-Silicium / `UniXNU/uefi-sheng@66421cb7` EDK2 基座与 Clang（clang 18.1.3 已验证）：

```sh
podman run --rm -v "$PWD/work_disk/uefi-sheng-ci":/repo:z localhost/mu-builder bash -c '
set -e; ln -sf /usr/bin/python3 /usr/local/bin/python; cd /repo
export WORKSPACE=/repo EDK_TOOLS_PATH=/repo/Mu_Basecore/BaseTools
export PACKAGES_PATH="/repo:/repo/Platforms/Lenovo:/repo/Common/Mu:/repo/Common/Mu_OEM_Sample:/repo/Mu_Basecore:/repo/Silicon/Qualcomm:/repo/Silicon/Silicium"
export CONF_PATH=/repo/Conf PYTHONPATH=/repo/Mu_Basecore/BaseTools/Source/Python
export PATH="/usr/bin:$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH"
python3 -B Mu_Basecore/BaseTools/Source/Python/build/build.py \
  -p tb710fuPkg/tb710fu.dsc -a AARCH64 -t CLANGPDB -b DEBUG \
  -D TB710FU_RAM_GIB=8 -D TB710FU_ENABLE_UFS=0 \
  -D FD_BASE=0xA7100000 -D FD_SIZE=0x300000 -D FD_BLOCKS=0x300 \
  -D ENABLE_SECUREBOOT=0 -D DEVICE_MODEL=0 -D MEMORY_PROTECTION=TRUE -D SHIP_MODE=FALSE \
  -D BUILDID_STRING=tb710fu-handoff -n 8'
```

产出 `SILICIUM_UEFI.fd`（3 MiB）与独立 `MENU.EFI`。

## 打包、部署与回退

```sh
# 1) 打包 boot_a 第一级引导（需要外部工具与自有设备 AVB 私钥/备份，见下）
python3 -B Platform/Lenovo/tb710fuPkg/pack_boot_a_esp_android.py <UEFI_FD> <OUTPUT_BOOT_A_IMG>

# 2) 首次固化 boot_a（Arch/Linux 内直写，写后必须回读 SHA-256 校验）
dd if=<OUTPUT_BOOT_A_IMG> of=/dev/disk/by-partlabel/boot_a bs=1M conv=fsync status=none
sha256sum /dev/disk/by-partlabel/boot_a

# 3) 把菜单与原厂安卓内核放到 ESP
cp MENU.EFI /boot/efi/EFI/TB710FU/MENU.EFI
cp ANDROID.IMG /boot/efi/EFI/TB710FU/ANDROID.IMG
```

`pack_boot_a_esp_android.py` 的外部输入可用环境变量覆盖：
`TB710FU_ROOT` / `TB710FU_LIVE_BOOT_A` / `TB710FU_PACKER` / `TB710FU_AVBTOOL` / `TB710FU_AVB_KEY`。
需要 `MultiBootKernelPatcher`、`avbtool.py`、与设备 AVB 公钥匹配的 RSA4096 私钥以及本机生产
`boot_a` 备份作为布局/AVB 模板。**本仓库不分发生产 `boot_a`、原厂安卓内核镜像或 AVB 私钥**。
提取方式见 `docs/SINGLE-SLOT-ESP-BOOT.md` §7。

日常改菜单或内核只需替换 ESP 文件，不刷 `boot_a`、不进 EDL；回退只需刷回刷机前生产 `boot_a` 备份。

## 菜单与串口命令

- 默认 3 s 倒计时进 Linux；主菜单：`Linux` / `Android` / `Fastboot` / `高级工具` / `重启` / `关机`。
- 高级工具：`Fastbootd`（仅写 `boot-fastboot` BCB，不切槽）、`EDL 9008`、`系统信息`、`串口诊断`、`关机`、`已移除（无 A/B 切槽）`。
- 串口 CDC-ACM（`1209:0001`，115200 8N1）：`boot` | `android` | `fastbootd` | `fastboot` | `recovery`（已废止） | `edl` | `diag` | `slot`（只读） | `resetslot`（已废止） | `reboot` | `shutdown` | `help`。

## 已知限制

- 当前实机验证配置为 **8 GiB** 机型；12 GiB 内存表需另行核对。
- 仅适用于 A 槽单槽启动、Bootloader 上锁且 AVB testkey 链匹配的设备；B 槽机型不适用。
- Recovery 启动项已废止；如需 recovery 请通过 ESP 侧 Linux/GRUB 或外部工具。
- 上游 `docs/` 中部分旧文档（如 `MENU_CONFIG.md`、`BOOT_TARGETS.md`）仍描述 `main` 的双槽机制，
  以本 README 与 `docs/SINGLE-SLOT-ESP-BOOT.md` 为准。

## 参考与许可

- 上游项目：[limingerf/unixnu-tb710uefi](https://github.com/limingerf/unixnu-tb710uefi)、
  [UniXNU/uefi-sheng](https://github.com/UniXNU/uefi-sheng)、
  [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
- 硬件事实来源：[SpendyYT/tb710fu-linux](https://github.com/SpendyYT/tb710fu-linux)
- 本分支新增/修改代码：BSD-2-Clause-Patent；引用的 EDK2 / Mu-Silicium 组件遵循其原始许可。
