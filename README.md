# UniXNU · TB710FU UEFI

联想小新 Pad Pro GT（TB710FU，SM8650Q-AB）的单槽双系统固件。**保留 Android，编译时在 macOS 和 Linux 中二选一。** 开机时，用户可以在 Android 和编入固件的另一套系统之间选择。切换系统不需要切换 A/B 槽。

[当前状态](#当前状态) · [编译固件](#编译固件) · [自行划分分区](docs/ESP_PARTITIONING.md) · [macOS 动态内存](docs/MACOS_MEMORY.md) · [准备启动文件](#准备启动文件) · [启动与充电](docs/MENU_CONFIG.md) · [启动目标和维护命令](docs/BOOT_TARGETS.md)

## 选择系统和内存

驻留固件位于 `boot_a`。它从内置 UFS LUN0 的 EFI 系统分区（ESP）加载 `EFI/TB710FU/MENU.EFI`。第一项和正常倒计时目标是编入的 macOS 或 Linux，第二项是 Android。菜单还提供 Fastboot、诊断、重启和关机等操作。

| 系统组合 | 编译参数 | 8 GiB 产物目录 | 12 GiB 产物目录 |
| --- | --- | --- | --- |
| Android + macOS | `TB710FU_OS=macos` | `macos-esp-8gb` | `macos-esp-12gb` |
| Android + Linux | `TB710FU_OS=linux` | `linux-esp-8gb` | `linux-esp-12gb` |

- **Android** 使用与本机 `vendor_boot_a`、`init_boot_a`、`dtbo_a` 匹配的原厂或自定义 ARM64 内核。菜单按镜像结构检查入口和可用内存，无需登记 ROM 版本、Root 管理器或内核摘要。
- **macOS** 通过同一 ESP 上的 `TBMEM.EFI` 读取 UniXNU 配置，按本次启动的可用范围筛选内存，再由 DarwinBoot 加载内核。支持 16 KiB 页、32 MiB 加载对齐及 LZMA 预链接内核。
- **Linux** 从同一 ESP 启动 ARM64 GRUB。Linux 内核、initrd、设备树及根文件系统的位置由 GRUB 和发行版配置决定。

`TB710FU_RAM_GIB` 指平板的物理内存容量。早期固件使用对应容量的内存表，因此两种系统选择和两种容量共形成四种组合。**每台设备只选一套**。驻留固件和菜单会核对系统及内存标识，切换组合时两者须匹配。仅复制另一套系统的文件不会增加第三个启动项。

## 当前状态

- **macOS**　12 GiB 设备已使用原有 A 槽固件和更新后的 ESP 启动。16 KiB 页、32 MiB 加载对齐，实测可用内存约 10.77 GiB。每次启动按实际空闲区间计算。Metal 短任务偶有耗时波动，仍在观察。详见[内存交接与实测记录](docs/MACOS_MEMORY.md)。
- **Android**　选择 Android 时直接交接 ESP 上的内核，跳过 `TBMEM.EFI`。12 GiB 设备此前已用原厂内核进入 Android 17 并解锁。自定义内核的交接仅完成离线验证。
- **关机充电**　退出充电页直接回到可操作的菜单，保留 PD 会话和实时电量。接线自动进入充电页的倒计时从菜单可操作时开始，持续 3 秒。
- **构建验证**　两种系统组合各有 8 GiB、12 GiB 两个版本，均通过编译和离线打包。8 GiB 的动态映射和本次 Linux 构建尚待实机验证。

> **已修复连接电脑 USB 数据线时，Android 偶发无法启动并自动重启的问题。** 在 12 GiB、OriginOS 7（Android 17）设备上，保持数据线连接，直接快选 Android 和从 macOS 重启后快选 Android 均已完成启动。详见[USB 交接与实测](docs/MENU_CONFIG.md#originos-7-接电脑启动)。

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

### 已有 ESP 时如何更新

如果已经使用 [#6](https://github.com/limingerf/unixnu-tb710uefi/pull/6) 的 A 槽固件和配套 ESP，继续使用原有 `+4` 入口的 Android 内核且只更新菜单时，先备份原 ESP，再在副本中替换同一系统组合、同一内存容量的 `EFI/TB710FU/MENU.EFI`。保留原配的 `ADSP.MBN`、`ADSP_DTB.MBN` 和 `STATE/MENU.RTN`。无需更换 Android 内核或重写 `boot_a`。若要改用其他内核，请先核对[入口与固件要求](#更换-android-内核)。缺少充电文件时，请按下方打包说明准备。

如需同时更新 macOS 动态内存支持，已有匹配的 A 槽固件和 16 KiB 预链接环境时，可按[四文件更新步骤](docs/MACOS_MEMORY.md)从原 ESP 的副本生成增量。两种容量共用动态筛选逻辑，仍须保留本机的早期内存表、菜单规格和 Apple 设备树。校验失败时，在退出 EFI 启动服务前返回菜单。

## 自行划分分区

固件不会自动分区。先核对本机 LUN0 的主备 GPT 和逻辑扇区大小。有可用的 FAT32 ESP 时优先复用。新建时从**未分配空间**中划出一个 GPT 类型为 EFI System Partition 的分区，另为第二系统安排存储。

| 区域 | 存放内容 |
| --- | --- |
| 原有 Android 分区 | 保留原系统和用户数据。`boot_a` 用作第一级固件容器 |
| LUN0 上的 FAT32 ESP | 菜单、Android Image、可选充电固件和所选系统的引导文件 |
| macOS 的 `unixnu` 或 Linux 根分区 | 按所选系统和数据量规划。macOS 的持久化 Data 还要与内核启动参数匹配 |

[分区指南](docs/ESP_PARTITIONING.md)给出了检查命令、可用空间计算、新建 ESP 的步骤以及已有 `unixnu` 的迁移示例。分区号和起止扇区由本机决定。缩短已有数据分区前，须核对文件系统和持久化数据实际占用范围。

## 准备启动文件

[离线打包工具](Scripts/prepare_esp.py)用本机原厂 Android v4 `boot_a.img` 备份作为第一级启动容器的模板。默认从该备份提取 Android 内核，也可以[单独指定内核](#更换-android-内核)。下面的示例使用 12 GiB 版本。请将变量指向自己的文件，输出目录须为新目录。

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
    │   ├── ANDROID.IMG               未压缩的 ARM64 Image，不含 boot 头
    │   ├── ADSP.MBN                  菜单电量计和关机 PD 充电
    │   ├── ADSP_DTB.MBN              与 ADSP.MBN 配套
    │   ├── STATE/MENU.CFG            关机充电开关持久化（默认开启）
    │   └── STATE/MENU.RTN            ADSP 停止失败时记住一次启动选择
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

将 `ESP/` 的内容放到分区根目录，使菜单路径为 `/EFI/TB710FU/MENU.EFI`。Linux 版还需自行准备 GRUB 所引用的配置和系统文件。macOS 版会按本机容量调整 Apple 设备树，并在 `manifest.json` 的 `memory_args` 中列出启动参数变化。请核对 [XNU 默认项和启动参数](docs/MENU_CONFIG.md#macos-的-unixnutoml)。不使用关机充电及菜单电量计时可同时省略两个 ADSP 参数，此时不会打包充电固件和重试记录。合并到已有 ESP 时，旧文件仍会保留。

## 更换 Android 内核

已经使用单槽 ESP 时，先确认改动落在哪个文件。**只修改了 `init_boot_a`、内核本身没变时，无需更换 `ANDROID.IMG`。** 更换内核或刷入包含新内核的 ROM 时，需同步 ESP 上的内核。Root 管理器的名字无法判断内核是否改变。

- **首次打包**可以在上面任一命令中加 `--android-kernel "$PRIVATE/patched-boot.img"`。保留 `--stock-boot` 作为本机 v4 模板。新参数只提供内核，生成的第一级固件容器不随内核改变。
- **已有 ESP** 可以在电脑上单独提取，输出文件须尚不存在。将结果放到 ESP 副本的 `EFI/TB710FU/ANDROID.IMG`，同时使用与本机系统和内存规格匹配的新版 `MENU.EFI`。不要把完整的 `boot.img` 改名放到 ESP，也不要用它覆盖承载 UEFI 的 `boot_a`。

```sh
python3 -B Scripts/tb710fu_android.py "$PRIVATE/patched-boot.img" "$PRIVATE/ANDROID.IMG"
```

两种方式都支持从 Android boot v0–v4 提取内核，也可直接读取 `Image`、`Image.gz` 和 `Image.lz4`。仅 LZ4 需要 Python 的 `lz4` 包。工具不迁移来源镜像中的 ramdisk、启动参数或签名，也不会安装 Root。系统仍使用本机 ABL 提供的 DTB 和 initrd。

工具输出的 `entry +4` 可沿用原先从 `0x90000004` 交接的单槽驻留固件。`entry +0` 还需要支持该入口的新版驻留固件。具体限制和失败处理见[Android 内核交接](docs/BOOT_TARGETS.md#android-内核交接)。

## 关机充电与返回菜单

**退出充电页无需重启。** 普通菜单、硬件信息页和充电页共用 ADSP 电量计。顶栏的 `~` 表示电压估算，`--%` 表示暂无有效读数。PD 表示适配器类型，功率按实际来源标注 USB 输入或电池净充入。

1. **仅充电开机（`pon=1` 且 ABL 未要求正常启动）触发 3 秒关机充电倒计时，并可在“高级工具 → 关机充电”或串口 `charger off` 关闭。** EDL/9008 复位、系统暖重启及电源键开机（`pon=0`）即使连着数据线也不会被切入关机充电；关闭开关后连 `pon=1` 场景也会跳过关机充电与首屏 ADSP 启动，直接按系统倒计时自动进入默认系统，便于无人值守调试。开启且为充电开机时，首屏保持原画面，等本次电量通道收到有效百分比，菜单可操作起倒计时 3 秒后经 ADSP 复核 USB 在线再进入关机充电。首次按键、触摸或串口输入均可取消。初始化超时或失败时保留手动菜单。
2. 充电页中短按电源可唤醒屏幕。**按任一音量键或长按电源约 2 秒**回到菜单，自动启动暂停。松手后再选系统。返回时保留 ADSP 和 PD 会话，无需写入 ESP。
3. **仅在充电页拔线关机**。USB 必须曾经在线，随后连续至少 3 次有效离线报告，持续至少 4 秒，且最新有效状态未提示仍在充电。回到菜单后拔线只更新状态。
4. 启动 Android、macOS 或 Linux 前先关闭 ADSP。会话已就绪且关停检查通过时直接交接。若硬件已启动却未获得本次电量回复、关停失败或清理失败，验证 `MENU.RTN` 中的选择后显示约 2.2 秒的提示，再冷复位。重试跳过 ADSP 和所有倒计时，只尝试所选系统一次。记录未写好时留在菜单。

[菜单与充电细节](docs/MENU_CONFIG.md) · [ADC5 采样](docs/PMIC_ADC.md) · [A 槽试启动与维护](docs/BOOT_TARGETS.md)

## 历史验证与来源

12 GiB、A 槽、原厂 .470 引导文件的设备上，已分轮验证充电页退出后直接回菜单并进入 macOS、独立充电器下显示 PD、退出后进入 Android。电量取自当前 ADSP 会话，未做全电量区间的误差标定。8 GiB 设备早期的 Android + Linux 和关机 PD 实测见 [#8](https://github.com/limingerf/unixnu-tb710uefi/pull/8)。四种构建的离线检查不能替代各机型上的启动、拔线关机或峰值功率测试。

- 感谢 Rayalexs 在 [#4](https://github.com/limingerf/unixnu-tb710uefi/pull/4)、[#5](https://github.com/limingerf/unixnu-tb710uefi/pull/5) 和 [#8](https://github.com/limingerf/unixnu-tb710uefi/pull/8) 中提供的单槽 ESP 和 ADSP 充电工作。电量计与菜单改进见 [#7](https://github.com/limingerf/unixnu-tb710uefi/issues/7) 及 [充电优化 PR](https://github.com/Rayalexs/tb710uefi/pull/1)。SMEM 和 GLINK 适配自 [UniXNU-tb710fu](https://github.com/limingerf/UniXNU-tb710fu/tree/a5a040f2e88b02248a1cbfa9b6ed96a29e631d82/package/Tb710fuAdsp)。
- 保留[早期单槽实现记录](docs/SINGLE-SLOT-ESP-BOOT.md)及[旧双槽 A/B 实测](docs/DUAL-SLOT-ROUNDTRIP.md)。旧版切槽和回票流程仅适用于对应历史固件。
- 基于 [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) 和 [TB710FU Linux 硬件资料](https://github.com/SpendyYT/tb710fu-linux)。板级代码采用 BSD-2-Clause-Patent，引用组件沿用各自许可。
