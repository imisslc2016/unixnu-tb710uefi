# 自行划分 ESP 和第二系统分区

[返回构建说明](../README.md) · [准备启动文件](../README.md#准备启动文件) · [A 槽试启动与确认](BOOT_TARGETS.md#试启动与确认)

**先确认本机有哪些分区，再决定是否需要新建 ESP。** 固件从 `boot_a` 启动，[第一级加载器](../Platform/Lenovo/tb710fuPkg/Applications/Tb710fuMenuLauncher/Tb710fuMenuLauncher.c)只在内置 UFS **LUN0** 上的 GPT 系统分区查找菜单。第二系统的根分区另行准备。8 GiB 和 12 GiB 指物理内存容量，不能据此推算磁盘布局。

| 现状 | 处理方法 |
| --- | --- |
| 已有可用的 FAT32 ESP | 备份、核对空间、合并文件。跳过分区和格式化 |
| LUN0 有连续未分配空间 | 从该区间划出 ESP，余下空间按第二系统需要安排 |
| 只有 Android 文件系统内部的剩余空间 | 先备份 Android 数据，在支持该文件系统和加密布局的离线环境中缩容或重建 `userdata`。重新检查 GPT 出现的未分配区间 |
| 已有存放 macOS 数据的 `unixnu` | 先核算[持久化 Data 的位置](#已有-unixnu-时如何保留-data)，再决定能否释放尾部空间 |

## 读取本机布局

以下命令适用于能直接访问平板 UFS 的 Linux 维护环境。先确认设备对应的 LUN、容量和现有分区。将 `DISK` 设为 **LUN0 整盘**设备路径。不同环境的设备名和分区号可能不同。

```sh
lsblk -b -o NAME,PATH,SIZE,LOG-SEC,TYPE,FSTYPE,PARTLABEL,PARTTYPE,MOUNTPOINTS
# 确认 DISK 后执行
sgdisk --verify "$DISK"
parted --script "$DISK" unit s print free
```

记录逻辑扇区大小、主备 GPT 校验结果、每个分区的类型、唯一 GUID、首尾 LBA 和每段空闲区间。主备不一致或工具提示修复时，先查明原因。修改前将**本机**主备 GPT、Android 启动链原件、已有 ESP、用户数据和第二系统备份到另一块盘。GPT 备份只保存分区表，不能恢复文件内容。

- ESP 的 GPT **类型 GUID** 为 `C12A7328-F81F-11D2-BA4B-00A0C93EC93B`，使用 FAT32。建议分区名为 `esp`，便于维护。只改卷标或分区名不会设置类型。参见 [UEFI GPT 规范](https://uefi.org/specs/UEFI/2.11/05_GUID_Partition_Table_Format.html)。
- 确认只有目标 ESP 提供本项目的 `EFI/TB710FU/MENU.EFI`。保留原有引导器，特别留意 Linux 版的 `EFI/BOOT/BOOTAA64.EFI` 是否与已有文件同名。
- 用实际打包的 `ESP/` 目录计算占用。一个含 ADSP 的示例中，macOS 文件约 143.4 MiB，Linux 引导文件约 70.7 MiB。后者未计入自行放入 ESP 的内核、initrd、设备树和 GRUB 配置。预留文件系统和后续升级空间。

## 有空闲区间时新建 ESP

下面以 **512 MiB** 为例。只使用 `print free` 列出的同一段连续空闲扇区，不占用相邻分区或备份 GPT。设空闲区间为 `[F, L]`，两端都计入，逻辑扇区大小为 `S` 字节。以 1 MiB 对齐，且 `S` 整除 1 MiB 时可按下式计算。

```text
A     = 1048576 / S
START = ceil(F / A) * A
END   = START + 512 * A - 1
要求   F <= START <= END <= L
```

逻辑扇区为 4096 字节时，1 MiB 为 256 个扇区，512 MiB 为 131072 个扇区。若起点需要向上对齐，剩余空间可能放不下完整的 512 MiB。可以调小容量并重新核算，或改用其他空闲区间。

**以下命令会立即写入 GPT。** 将 `START` 和 `END` 设为核对后的十进制 LBA。仅在目标分区均已卸载且磁盘可离线维护时执行。保留原 GPT，不要创建新分区表。

```sh
parted "$DISK" unit s mkpart esp fat32 "$START"s "$END"s
parted "$DISK" unit s print
```

从输出核对新分区的首尾 LBA，再将 `N` 设为它的实际编号。指定 `fat32` 只为分区工具提供类型提示，文件系统还需单独创建。

```sh
parted "$DISK" set "$N" esp on
parted "$DISK" align-check optimal "$N"
sgdisk --verify "$DISK"
sgdisk --info="$N" "$DISK"
lsblk -b -o PATH,SIZE,LOG-SEC,FSTYPE,PARTLABEL,PARTTYPE,MOUNTPOINTS "$DISK"
```

若内核未重新读取分区表，先在维护环境中重新读取并核对设备节点。以 `parted unit s` 和 `sgdisk` 的逻辑扇区为准。将 `NEW_ESP` 设为刚才创建且未挂载的**空分区节点**，核对它的父盘、编号、容量和类型。仅对这个新分区执行格式化。以下例子适用 4096 字节逻辑扇区、约 512 MiB 的 ESP，每簇一个扇区。

```sh
mkfs.fat -F 32 -s 1 -n ESP "$NEW_ESP"
fsck.fat -n "$NEW_ESP"
```

其他容量或扇区大小应重新核对 FAT32 簇数。不要强行使用会产生簇数不足警告的参数。命令细节见 [GNU Parted 手册](https://www.gnu.org/software/parted/manual/parted.pdf)和 [mkfs.fat 手册](https://man7.org/linux/man-pages/man8/mkfs.fat.8.html)。

## 第二系统放在哪里

- **Android + Linux** 将 ARM64 GRUB 放到 ESP 的 `EFI/BOOT/BOOTAA64.EFI`。Linux 根文件系统通常使用独立分区。按发行版要求建立文件系统，确认 GRUB 的搜索条件、内核的 `root=` 与新分区的 UUID 或 PARTUUID 一致。
- **Android + macOS** 将 `EFI/UniXNU` 和 `EFI/TB710FU/TBMEM.EFI` 放在 ESP。[已有匹配环境的内存更新](MACOS_MEMORY.md)不改变分区大小。内置 UFS 根布局使用另一个 GPT 分区，通常命名为 `unixnu`，与 `tb710fu-root-partition=unixnu` 对应。在空闲区新建时可沿用 Linux filesystem data 类型（`0FC63DAF-8483-4772-8E79-3D69D8477DE4`），按目标 UniXNU 版本部署根镜像和种子。不要将该分区格式化为 FAT32。
- 两种布局都要保留与所选 Android 内核匹配的启动分区及厂商模块。日常选系统不改 A/B 优先级，也无需为第二系统再占用一个 Android 启动槽。

## 已有 unixnu 时如何保留 Data

先检查实际的 `unixnu.toml`、内核版本、Data 头和种子。以下只适用于 `data-persist=2` 且根与 Data **共用同一分区**的尾部布局。若配置了独立的 `tb710fu-data-partition`，先查明那个分区的 Data、日志和导出区位置，改分区名不会自动迁移数据。参见 [TB710FU 启动参数](https://github.com/limingerf/UniXNU-tb710fu/blob/7103b17ddaa5dc6f8ddebaf5589e3e7b3de6bd79/docs/BOOT_ARGS.md)和 [UniXNU 用户数据说明](https://github.com/UniXNU/UniXNU/blob/0c1bac3d51a3009dca1708b15a5198f4b43d057a/docs/zh/concepts/userdata.md)。

```text
低地址  [ 根镜像 ][ 间隔 ][ Data 头 | 位图 | 数据块 ][ 日志和导出预留 ]  高地址
```

以字节为单位，分区末端和 Data 末端均取**最后一个字节之后**的位置。该布局按 4096 字节存储块计算，与 XNU 使用的 16 KiB 内存页无关。设种子对应的数据块数为 `P`，预留量为 `R` MiB。

```text
partition_end = (last_lba + 1) * S
data_end      = partition_end - R * 1048576
bitmap_blocks = ceil(P / (4096 * 8))
data_start    = data_end - (1 + bitmap_blocks + P) * 4096
```

若希望原地保留 Data，应同时验证新旧的 `data_start` 和 `data_end` 完全相同、头部标识与校验和匹配、根镜像与 Data 之间仍有足够间隔，且尾部能容纳实际使用的日志和导出区。迁移前单独导出旧日志，它们的位置可能被新 ESP 覆盖。

**一个 256 GB 设备的例子**使用 4096 字节逻辑扇区，保持 `unixnu` 起点及种子不变。分区尾部缩短 512 MiB，同时将原先 1024 MiB 的预留改为 `log-reserve=512`，两项相抵，Data 起止字节保持不变。对齐后可建 511 MiB ESP。只改其中一项会使 Data 偏移 512 MiB。其他布局须重新计算，尤其要核实原内核实际使用的默认预留。

新 GPT 和匹配的启动参数应一起生效。恢复旧启动链时也要一起恢复原布局与参数。避免在中间状态启动旧内核或执行 Data 初始化。

## 放入文件并回读

将[打包输出](../README.md#准备启动文件)中 `ESP/` 的内容合并到目标 ESP 根目录，保留无关文件。同步写入、卸载并重新只读挂载。首次启动前，将 `STAGE` 设为含 `manifest.json` 的目录，`MOUNT` 设为只读挂载点，可执行以下检查。

```sh
python3 - "$STAGE/manifest.json" "$MOUNT" <<'PY'
import hashlib, json, pathlib, sys
manifest, root = map(pathlib.Path, sys.argv[1:])
files = json.loads(manifest.read_text(encoding="utf-8"))["files"]
for name, expected in files.items():
    data = (root / name).read_bytes()
    if len(data) != expected["bytes"] or hashlib.sha256(data).hexdigest() != expected["sha256"]:
        raise SystemExit(f"mismatch: {name}")
print(f"OK: {len(files)} files")
PY
```

检查覆盖清单中列出的文件。正常退出充电页不会改写 `STATE/MENU.RTN`。保留该文件，供 [ADSP 停止失败时的一次性重试](MENU_CONFIG.md#退出充电与返回菜单)使用。最后核对主备 GPT、系统配置、A 槽状态以及已按设备要求签名的启动容器。`boot_a.unsigned.img` 仅用于后续签名，不放进 ESP。
