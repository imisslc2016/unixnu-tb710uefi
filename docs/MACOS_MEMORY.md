# TB710FU 的 macOS 动态内存交接

**沿用本机 A 槽已有的 8 GiB 或 12 GiB macOS 固件。只为 macOS 生成新的内存描述。** 两档共享同一套 `TBMEM.EFI` 逻辑，早期固件、菜单和 Apple 设备树仍需匹配设备。只在用户选中 macOS 或原有倒计时进入 macOS 后启动该程序。Android 的内核、DTB、initrd、启动参数和分区布局均沿用原件。

## 用现有 ESP 生成更新文件

适用于已能引导的 TB710FU A 槽 macOS，16 KiB 页、32 MiB 对齐，XNU 包含窗口外内存接收和 4 GiB 分组选取补丁。使用现有固件对应的菜单与未启动过的静态 Apple 设备树。保留原设备的 CPU、串号、Data 和外设配置。8 GiB 机型不要使用其他机器的完整镜像。

要求原设备树里的高位窗口与下表相符，`excluded` 和 `outside` 均为 64 对空表。仅支持已有 DBI 和音频保留项，或已有下文三项保留的布局。早期仅映射 5 GiB 的 8 GiB 版本须先确认中间两段常规内存已经在本机固件开放。程序不自动扩大旧固件授权的范围。

| 匹配档位 | DDR 高位物理区间，右端不含 | 高位交接上限 | 高位窗口上限 |
| --- | --- | --- | --- |
| 8 GiB | `0x880000000–0xA00000000` | `0xA00000000` | `0x180000000` |
| 12 GiB | `0x880000000–0xB00000000` | `0xAEF600000` | `0x26F600000` |

Python 3.11 或以上。在源码树中使用本次构建的同档应用和 `profile.json`。如使用离线更新包，请保留同版的 `tb710fu_android.py` 和 `tb710fu_memory.py`，在解压目录运行第二条。`--source` 指向已有 ESP 的文件夹副本，目录下直接有 `EFI`。两条命令任选其一。

```sh
python -B Scripts/stage_memory_update.py --source old-esp --firmware Artifacts/macos-esp-8gb --output new-8
python -B stage_memory_update.py --source old-esp --output new-8
```

新目录的 `receipt.json` 列出输入和输出摘要。`overlay` 只有以下四个文件，需整组使用。工具不写输入目录，不产生启动分区、Android 内核或整张 ESP 镜像。备份原 ESP，包括原菜单和 `STATE`，以便整组回退。

- `EFI/TB710FU/MENU.EFI` 仍按本机容量核对常驻固件。可见性检查只读取文件信息和默认配置。
- `EFI/TB710FU/TBMEM.EFI` 在独立应用里运行。它不会安装全局加载协议、写入启动变量、发布新磁盘或安装新驱动。
- `EFI/UniXNU/Payloads/kernel.macho.adt` 以 `0x80000000` 为 DRAM 起点，保留主窗口起点 `0x880000000`。`dram-size` 包含两组 DDR 之间的地址空洞。空洞不会作为 RAM 交给 XNU。
- `EFI/UniXNU/unixnu.toml` 添加 `outside-bs=0 outside-splash-tail=0`。如超出项目预算，工具只移除 `serial=3`、`debug=0x14e` 两个诊断选项，并记录在回执。仍超长时拒绝生成。保留个人 Data 参数。

## 交接顺序

1. 不变的早期固件创建本档内存表，记录 ABL 的 DTB 和 initrd。Android 继续走原有的 [Android 交接](BOOT_TARGETS.md)。`TBMEM.EFI` 缺失时 macOS 入口不可用。
2. macOS 子程序读取已记录的地址、边界和 CRC。原始 DTB 地址须与 HOB 一致。校验容量、两组 DDR、`/memory`、`/reserved-memory`、FDT 保留表。忽略零长度占位，扣除全部有地址的固定保留项和 Android 两个缓冲区。仅声明 Linux 动态分配大小的节点不推测物理地址。
3. 与已核对的常规 RAM 范围取交集，保留固件、PIL、GPU、显示、音频和 12 GiB 顶部保护区。额外保留 DBI `0xA6100000+0xF00000`、音频 DMA `0xD0000000+0x10000` 和高位前缀 `0x880000000+0x200000`。按 16 KiB 向内对齐，主窗口上限按 2 MiB 向下取整。
4. 只修改 DarwinBoot 的内存表副本与本次启动的 Apple 设备树副本。选择高位主窗口时保持 32 MiB 对齐。低位表只接受 4 GiB 以下、没有运行时标记和读写保护的 `EfiConventionalMemory`，按 64 KiB 对齐，最小 1 MiB，最多列 16 段。禁止引入 EFI 启动服务、显示尾段和未使用的 PIL 区。
5. 每次取得最终内存表和重试 `ExitBootServices` 时重新筛选，期间不调用内存分配服务。交接前的容量错配、CRC 错误、文件错误均返回菜单，不回退到无筛选的加载器。退出启动服务后不能再返回 EFI 菜单。

本机 Mu 的 `GetMemoryMap` 可以在同一段常规内存上同时列出多种缓存能力（`0x100F`）。其中 `EFI_MEMORY_WP` 表示缓存模式。它与 `EFI_MEMORY_WB` 同时出现时，保留该段继续参与筛选。单独的 WP、读保护 `EFI_MEMORY_RP`、只读 `EFI_MEMORY_RO` 和 `EFI_MEMORY_RUNTIME` 仍会阻止低位内存交接。筛选不改任何内存属性。

## 离线复核

使用打好补丁的源目录、Clang 和 Python 3.11+。macOS 构建工作流会在主机上检查两档内存和 Android 分流。默认测试在临时目录生成只有长度与头部字段的模拟文件，不执行 Android 代码。可额外指定 `--android /path/to/ANDROID.IMG` 以本机提取的原厂或自定义内核进行相同检查。保留区变化、晚分配、溢出和拒绝路径均在模拟的 EFI 服务上验证。

```sh
python -B Scripts/tests/run_memory.py --edk /path/to/Mu_Basecore --driver /path/to/DarwinBootPkg/Driver --unixnu /path/to/UniXNUPkg
```

上机对照需要实际读出 `hw.memsize`、`hw.memsize_usable`、`vm.pages_excluded` 和 `/chosen` 中两张表。还需分别进入 Android 和 macOS，确认音频、GPU、触控与睡眠恢复。主机回放不测量运行性能或实际接收的页数。

## 12 GiB 实机观察

在同一台 12 GiB 设备上保留原有 A 槽固件，只更新 ESP。XNU 页大小为 16 KiB，内核加载对齐为 32 MiB。修正 DXE 缓存属性筛选后，低位表增加 7 段，共 1,205.75 MiB。`hw.memsize_usable` 从 9.592 GiB 增至 10.769 GiB，`vm.pages_excluded` 保持 10,369 页。每次交接都重新计算可用区间，其他设备的结果可能不同。8 GiB 仅完成编译与离线验证。

测试中偶尔出现 Metal 短任务耗时变长。同一内核、同一份扩容后的内存映射下，两次启动均使用电池，在解锁桌面各测 72 组，每组三次 1 MiB 填充，合计耗时中位数分别为 1.42 ms 和 2.08 ms。独立分段计时显示差异主要出现在等待命令完成阶段。现阶段没有足够证据将其归因于内存分配，暂不作此判断，后续继续观察。

## 参考

- [同型号的 8 GiB 物理区间与硬件预留](https://github.com/limingerf/UniXNU-tb710fu/blob/7103b17d/docs/MEMORY_MAP_8GB.md)
- [同型号 12 GiB 的低位内存保留策略和试验记录](https://github.com/limingerf/UniXNU-tb710fu/blob/5568b20cb4678a270f89b9f50f4c69234ddf25f2/docs/MEMORY_MAP_12GB.md)
- [一加平板 2 Pro 从实机 FDT 推导映射的思路](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/f54fbf6c57a8a744725562eb211d82712d6c9869/docs/ARCHITECTURE.md#L83-L87)
