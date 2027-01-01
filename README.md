# UniXNU · TB710FU UEFI

联想小新 Pad Pro GT（TB710FU，SM8650Q-AB）的单槽双系统固件。**保留原厂 Android，编译时在 macOS 和 Linux 中二选一。** 开机时，用户可以在 Android 和编入固件的另一套系统之间选择。切换系统不需要切换 A/B 槽。

[当前状态](#当前状态) · [编译固件](#编译固件) · [自行划分分区](docs/ESP_PARTITIONING.md) · [macOS 动态内存](docs/MACOS_MEMORY.md) · [准备启动文件](#准备启动文件) · [启动与充电](docs/MENU_CONFIG.md) · [启动目标和维护命令](docs/BOOT_TARGETS.md)

## 选择系统和内存

驻留固件位于 `boot_a`。它从内置 UFS LUN0 的 EFI 系统分区（ESP）加载 `EFI/TB710FU/MENU.EFI`。第一项和正常倒计时目标是编入的 macOS 或 Linux，第二项是 Android。菜单还提供 Fastboot、诊断、重启和关机等操作。

| 系统组合 | 编译参数 | 8 GiB 产物目录 | 12 GiB 产物目录 |
| --- | --- | --- | --- |
| Android + macOS | `TB710FU_OS=macos` | `macos-esp-8gb` | `macos-esp-12gb` |
| Android + Linux | `TB710FU_OS=linux` | `linux-esp-8gb` | `linux-esp-12gb` |

- **Android** 使用与本机 `vendor_boot_a`、`init_boot_a`、`dtbo_a` 匹配的原厂内核。菜单选择 Android 后由驻留固件完成交接。
- **macOS** 通过同一 ESP 上的 `TBMEM.EFI` 读取 UniXNU 配置，按本次启动的可用范围筛选内存，再由 DarwinBoot 加载内核。支持 16 KiB 页、32 MiB 加载对齐及 LZMA 预链接内核。
- **Linux** 从同一 ESP 启动 ARM64 GRUB。Linux 内核、initrd、设备树及根文件系统的位置由 GRUB 和发行版配置决定。

`TB710FU_RAM_GIB` 指平板的物理内存容量。早期固件使用对应容量的内存表，因此两种系统选择和两种容量共形成四种组合。**每台设备只选一套**。驻留固件和菜单会核对系统及内存标识，切换组合时两者须匹配。仅复制另一套系统的文件不会增加第三个启动项。

## 当前状态

- **macOS**　12 GiB 设备已使用原有 A 槽固件和更新后的 ESP 启动。16 KiB 页、32 MiB 加载对齐，实测可用内存约 10.77 GiB。每次启动按实际空闲区间计算。Metal 短任务偶有耗时波动，仍在观察。详见[内存交接与实测记录](docs/MACOS_MEMORY.md)。
- **Android**　选择 Android 时直接交接原厂内核，跳过 `TBMEM.EFI`。12 GiB 设备已进入 Android 17 并解锁。另有两次在开机动画前黑屏，接线和复位方式的影响待复核。
- **构建验证**　两种系统组合各有 8 GiB、12 GiB 两个版本，均通过编译和离线打包。8 GiB 的动态映射和本次 Linux 构建尚待实机验证。

## 编译固件

在 [GitHub Actions 工作流](.github/workflows/build-uefi.yml) 中选择 `Run workflow`，指定 `os` 和 `ram`。每次构建输出一套文件。手动工作流默认 Linux、12 GiB，命令行默认 Linux、8 GiB。建议显式指定这两项。

本地构建使用 Linux、Python 3.11+、Clang、LLD、LLVM、NASM、ACPI 工具和 EDK2 BaseTools。按工作流准备 `MU_ROOT` 和 `LLVM_BIN`，从仓库根目录执行与设备对应的一条命令。

```sh
# Android + macOS
TB710FU_OS=macos TB710FU_RAM_GIB=8  bash Scripts/build.sh
TB710FU_OS=macos TB710FU_RAM_GIB=12 bash Scripts/build.sh

# Android + Linux
TB710FU_OS=linux TB710FU_RAM_GIB=8  bash Scripts/build.sh
TB710FU_OS=linux TB710FU_RAM_GIB=12 bash Scripts/build.sh
```

构建基座为 [uefi-sheng](https://github.com/UniXNU/uefi-sheng/tree/66421cb7bb5694843aec8de1ca3d1de4c20cca38) 及其子模块。先在 Mu_Basecore 应用基座的 `Resources/MuPatches/Gic-Spurious.patch`，构建 BaseTools 并准备 Conf。仅 macOS 需要 [DarwinBoot](https://github.com/UniXNU/DarwinBoot/tree/65b337aa6589121f6cea8305eef38aaa5d839146) 和 [UniXNU](https://github.com/UniXNU/UniXNU/tree/0c1bac3d51a3009dca1708b15a5198f4b43d057a)。先给 DarwinBoot 依次应用 [0002](Patches/0002-darwinboot-lzma-kernel.patch)、[0007](Patches/0007-darwinboot-tb710fu-memory.patch)，再给 UniXNU 依次应用 [0006](Patches/0006-unixnu-selected-xnu.patch)、[0008](Patches/0008-unixnu-private-loader.patch)。将 `DarwinBootPkg` 和 `UniXNUPkg` 放入 `MU_ROOT`。

在 `Artifacts/<系统>-esp-<内存>gb/` 中取出同一次构建的 `SILICIUM_UEFI.fd`、`BootShim.bin`、`MENU.EFI` 和 `profile.json`。macOS 版还要取出同次构建的 `TBMEM.EFI`。[产物检查](Scripts/check_profile.py)会核对内存表、驱动、系统入口和关机充电组件。仓库根下原有的 `Artifacts/SILICIUM_UEFI.fd` 与 `Artifacts/12gb/` 是旧构建。

### 已有 macOS ESP 时如何更新

已有匹配的 A 槽固件和 16 KiB 预链接环境时，可按[四文件更新步骤](docs/MACOS_MEMORY.md)从原 ESP 的副本生成增量。更新保留原厂 Android、充电文件和已有分区，无需重写 `boot_a`。两种容量共用动态筛选逻辑，仍须保留本机的早期内存表、菜单规格和 Apple 设备树。校验失败时，在退出 EFI 启动服务前返回菜单。

## 自行划分分区

固件不会自动分区。先核对本机 LUN0 的主备 GPT 和逻辑扇区大小。有可用的 FAT32 ESP 时优先复用。新建时从**未分配空间**中划出一个 GPT 类型为 EFI System Partition 的分区，另为第二系统安排存储。

| 区域 | 存放内容 |
| --- | --- |
| 原有 Android 分区 | 保留原系统和用户数据。`boot_a` 用作第一级固件容器 |
| LUN0 上的 FAT32 ESP | 菜单、原厂 Android Image、可选充电固件和所选系统的引导文件 |
| macOS 的 `unixnu` 或 Linux 根分区 | 按所选系统和数据量规划。macOS 的持久化 Data 还要与内核启动参数匹配 |

[分区指南](docs/ESP_PARTITIONING.md)给出了检查命令、可用空间计算、新建 ESP 的步骤以及已有 `unixnu` 的迁移示例。分区号和起止扇区由本机决定。缩短已有数据分区前，须核对文件系统和持久化数据实际占用范围。

## 准备启动文件

[离线打包工具](Scripts/prepare_esp.py)读取本机原厂 Android v4 `boot_a.img` 备份，提取原厂 ARM64 Image，并生成新的未签名启动容器。下面的示例使用 12 GiB 版本。请将变量指向自己的文件，输出目录须为新目录。

| 变量 | 本地输入 |
| --- | --- |
| `STOCK` | 含原厂 `boot_a.img`、同版 `adsp.mbn` 和 `adsp_dtb.mbn` 的目录 |
| `PRIVATE` | 工作目录。macOS 版提供完整的 `EFI/UniXNU/`，Linux 版提供已配置的 `BOOTAA64.EFI` |
| `PRELINK` | 仅 macOS 需要，存放与内核同次预链接的 `build-result.json` |

### Android + macOS

```sh
python3 -B Scripts/prepare_esp.py --firmware Artifacts/macos-esp-12gb \
  --stock-boot "$STOCK/boot_a.img" --unixnu "$PRIVATE/EFI/UniXNU" \
  --kernel-result "$PRELINK/build-result.json" \
  --adsp "$STOCK/adsp.mbn" --adsp-dtb "$STOCK/adsp_dtb.mbn" \
  --output "$PRIVATE/macos-stage"
```

### Android + Linux

```sh
python3 -B Scripts/prepare_esp.py --firmware Artifacts/linux-esp-12gb \
  --stock-boot "$STOCK/boot_a.img" --grub "$PRIVATE/BOOTAA64.EFI" \
  --adsp "$STOCK/adsp.mbn" --adsp-dtb "$STOCK/adsp_dtb.mbn" \
  --output "$PRIVATE/linux-stage"
```

两条命令均输出 `boot_a.unsigned.img`、`ESP/` 和含文件长度与 SHA-256 的 `manifest.json`。工具只准备文件，不安装操作系统、不签名、不写设备。**未签名容器不能直接刷入**。部署前按本机启动链和 AVB 描述符核对签名、原厂备份及恢复方式。

```text
ESP/
└── EFI/
    ├── TB710FU/
    │   ├── MENU.EFI                  两版共有
    │   ├── TBMEM.EFI                 仅 macOS，动态内存交接
    │   ├── ANDROID.IMG               原厂 Image，不含 Android boot 头
    │   ├── ADSP.MBN                  关机 PD 充电
    │   ├── ADSP_DTB.MBN              与 ADSP.MBN 配套
    │   └── STATE/MENU.RTN            退出充电后暂停一次
    ├── BOOT/BOOTAA64.EFI             仅 Linux
    └── UniXNU/                       仅 macOS
        ├── unixnu.toml
        └── Payloads/
            ├── kernel.macho
            ├── kernel.macho.adt
            ├── kernel.macho.gpuaddon
            ├── kernel.macho.trustcache
            ├── kernel.macho.vroot
            └── scratch-data.img
```

将 `ESP/` 的内容放到分区根目录，使菜单路径为 `/EFI/TB710FU/MENU.EFI`。Linux 版还需自行准备 GRUB 所引用的配置和系统文件。macOS 版会按本机容量调整 Apple 设备树，并在 `manifest.json` 的 `memory_args` 中列出启动参数变化。请核对 [XNU 默认项和启动参数](docs/MENU_CONFIG.md#macos-的-unixnutoml)。不使用关机充电时可同时省略两个 ADSP 参数，此时不会打包充电固件和返回记录。合并到已有 ESP 时，旧文件仍会保留。

## 关机充电与返回菜单

1. 关机插线后，固件复核启动原因和 USB 供电。符合条件时先显示 **5 秒**可操作菜单，按键、触摸或串口输入可取消。正常系统倒计时独立配置。
2. 进入充电页面后，由 ADSP 固件负责 Type-C/PD 协商。页面通过 GLINK 读取电量计、充电状态和适配器类型，取代旧版 `battery.cap` 能量积分估算。优先显示 USB 输入功率，必要时显示标有“电池”的净充电功率，缺少有效数据时显示 `-- W`。PD 标志不代表特定瓦数。
3. 短按电源可唤醒屏幕。**按任一音量键或长按电源约 2 秒**可退出充电。初始化过 ADSP 后会冷复位，预置的 `STATE/MENU.RTN` 让下次启动暂停在菜单，消费后恢复正常。
4. **拔线关机**要求 USB 曾经在线，随后连续收到至少 3 次有效离线报告，持续至少 4 秒，且最新有效状态未提示仍在充电。启动时暂时离线、通信超时或单次读数失败均不足以触发关机。

[菜单与充电细节](docs/MENU_CONFIG.md) · [ADC5 采样](docs/PMIC_ADC.md) · [A 槽试启动与维护](docs/BOOT_TARGETS.md)

## 历史验证与来源

12 GiB、原厂 .470 的集成版曾验证 Android 交接、macOS 启动、关机插线、PD 和功率显示、双路背光熄灭与唤醒、冷复位后暂停菜单。历史 8 GiB 的 Android + Linux 和关机 PD 实测见 [#8](https://github.com/limingerf/unixnu-tb710uefi/pull/8)。这些记录对应各自版本。当前四种构建的离线检查不覆盖所有设备的实机启动、拔线关机或充电峰值。

- 感谢 Rayalexs 在 [#4](https://github.com/limingerf/unixnu-tb710uefi/pull/4)、[#5](https://github.com/limingerf/unixnu-tb710uefi/pull/5) 和 [#8](https://github.com/limingerf/unixnu-tb710uefi/pull/8) 中提供的单槽 ESP 和 ADSP 充电工作。电量计与菜单改进见 [#7](https://github.com/limingerf/unixnu-tb710uefi/issues/7) 及 [充电优化 PR](https://github.com/Rayalexs/tb710uefi/pull/1)。SMEM 和 GLINK 适配自 [UniXNU-tb710fu](https://github.com/limingerf/UniXNU-tb710fu/tree/a5a040f2e88b02248a1cbfa9b6ed96a29e631d82/package/Tb710fuAdsp)。
- 保留[早期单槽实现记录](docs/SINGLE-SLOT-ESP-BOOT.md)及[旧双槽 A/B 实测](docs/DUAL-SLOT-ROUNDTRIP.md)。旧版切槽和回票流程仅适用于对应历史固件。
- 基于 [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) 和 [TB710FU Linux 硬件资料](https://github.com/SpendyYT/tb710fu-linux)。板级代码采用 BSD-2-Clause-Patent，引用组件沿用各自许可。
