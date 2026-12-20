# RVA23 + Sv57 EFI 引导程序

在 `rva23s64,sv57=on` 机器、EDK2 (OVMF) 固件下运行的引导程序。它用 gnu-efi 编写，从 ESP 加载 ELF64 内核，安装自己的 Sv57 五级页表，`ExitBootServices` 后把控制权交给内核。

## 目录结构

| 文件 | 说明 |
|------|------|
| `bootloader/boot.c` | EFI 应用：平台信息、FDT/MP/GOP 探测、ELF 加载、Sv57 页表、退出引导服务、跳转 |
| `bootloader/fdt.c/.h` | 轻量 Flattened Device Tree 解析，读取 `riscv,isa`、`mmu-type`、CPU 数量 |
| `bootloader/boot.h` | 引导程序 ↔ 内核的 handoff 协议（`rva23_boot_info_t`） |
| `kernel/` | 测试内核：裸机 RISC-V ELF，验证 Sv57 与 handoff，UART/屏幕输出，交互式 Shell（UART + USB 键盘输入） |
| `kernel/drivers/usbkbd.c/.h` | 最小 xHCI + HID 启动协议键盘驱动，把 USB 键盘输入送入 Shell |
| `kernel/smp.c/.h` | 通过 SBI HSM 启动所有 AP、独立栈、任务队列与调度循环 |
| `kernel/drivers/pcie.c/.h` | 通过 GPEX ECAM 直接枚举 PCIe 设备（`pcie` 命令） |
| `kernel/drivers/gpu/virtio_gpu.c/.h` | virtio-vga（virtio-gpu 2D）驱动：现代 PCI 初始化、控制 virtqueue、扫描输出与 flush |
| `kernel/drivers/block/block.c/.h` | 通用块设备管理层：设备注册表、按名字查找、枚举遍历（`blk` 命令）；分区设备记录父设备与起始 LBA |
| `kernel/drivers/block/gpt.c/.h` | GPT 分区表：CRC32 校验、header/entry 解析、分区注册为块设备、`part` 命令、创建保护 MBR + 主/备份 GPT |
| `kernel/drivers/block/virtio_blk.c/.h` | virtio-blk 驱动（virtio-mmio bus，兼容 version 1/2），注册块设备并支持扇区读 |
| `kernel/drivers/block/nvme.c/.h` | PCIe NVMe 驱动：ECAM 扫描、控制器初始化、admin/I/O 队列、IDENTIFY 与 READ/WRITE，注册为块设备 |
| `kernel/fs/fs.c/.h` | 简易挂载表：`mount` / `umount`，保存每个挂载的几何信息 |
| `kernel/fs/ext4.c/.h` | 只读 ext4：superblock/group desc 解析、inode 读取、extent 树与间接块映射、目录遍历与文件读取 |
| `kernel/fs/fat32.c/.h` | 只读 FAT32：BPB 解析、FAT 链遍历、8.3 与长文件名（LFN）解码、目录遍历与文件读取 |
| `kernel/elfldr/elf64.h` | ELF64 文件头/程序头定义（RISC-V、小端、ET_EXEC） |
| `kernel/elfldr/elf_api.h` | 内核 ↔ 客户程序的 API 表（`putc` / `printf`）与入口函数类型 |
| `kernel/elfldr/elfldr.c/.h` | ELF64 加载器：读取文件、校验、装载 PT_LOAD、跳到入口并带回退出码 |
| `user/hello.c`、`user/linker.ld` | 示例客户程序：freestanding ELF64，链接于 `0x83000000`，入口为 `main` |
| `kernel/fs/mkfs.c` | `mkfs` 格式化：创建单块组 ext4（4KB 块、256B inode、extent、FILETYPE），含根目录、lost+found 与 README.txt |
| `kernel/mm.c/.h` | Sv57 五级页表管理：独立根表、恒等映射、4KB map/unmap、地址翻译与 PTE 链转储；通用 4KB 页分配器 |
| `kernel/slub.c/.h` | 类 Linux SLUB 分配器：kmem_cache、slab freelist、kmalloc/kfree、尺寸分级缓存 |
| `kernel/shell.c/.h` | 交互式 Shell 与全部 `cmd_*` 命令实现 |
| `kernel/kernel.h` | `shell.c` 使用的底层辅助函数声明（CSR/SBI、内存映射、行编辑） |
| `kernel/stdio.c/.h` | 基于 `uart_putc()` 的轻量 `printf()`（含字符串宽度对齐） |
| `kernel/fbcon.c`、`font.h` | 帧缓冲文本控制台，用 EDK2 8x19 ASCII 点阵字体把 Shell 画到 GOP framebuffer |
| `Makefile` | 构建 `boot.efi` 与 `kernel/kernel.elf`，生成 ESP、启动 QEMU |
| `scripts/make-esp.sh` | 创建 64 MiB FAT32 ESP（`EFI\BOOT\BOOTRISCV64.EFI`、`kernel.elf`、`startup.nsh`） |
| `scripts/run-qemu.sh` | 用编译好的 OVMF 和 `rva23s64,sv57=on` 启动 QEMU |

## 前置条件

* 交叉工具链：`riscv64-linux-gnu-gcc`、`riscv64-linux-gnu-ld`、`riscv64-linux-gnu-objcopy`
* gnu-efi：默认使用 `./gnuefi-riscv64`，可用 `GNUEFI_DIR=` 覆盖
* QEMU：`/opt/qemu/bin/qemu-system-riscv64`
* 固件：使用 Qemu 自带的 OVMF 固件，复制一份 vars.fd，避免修改原文件
* `mkfs.fat` / `mtools`（脚本会自动把 `/usr/sbin` 加入 PATH）

## 构建与运行

```bash
make        # boot.efi + kernel/kernel.elf
make esp    # 生成 esp.img（FAT32）
make run    # 生成 ESP，并以 RVA23 + Sv57 启动 QEMU（8 核 / 4GB）

# 常用覆盖参数
SMP=2 MEM=2G make run
GFX=0 make run                      # 仅串口，不开图形窗口
FB_DISPLAY=none make run            # headless（framebuffer 仍在，可用 monitor screendump）
USB=0 make run                      # 不添加 USB 键盘/鼠标
FW_CODE=/path/to/CODE.fd FW_VARS=/path/to/VARS.fd make run
```

`startup.nsh` 会执行 `FS0:\EFI\BOOT\BOOTRISCV64.EFI`。之所以需要它，是因为提供的
`RISCV_VIRT_VARS.fd` 中可能没有预置 boot option；UEFI Shell 会自动运行 ESP 根目录下的
`startup.nsh`。

`make run` 默认添加 `-device ramfb -display gtk`：QEMU 窗口中的画面与串口 Shell
完全同步（所有 `uart_putc` 都会同时写入 framebuffer）。`ramfb` 由 EDK2 的
`QemuRamfbDxe` 提供 GOP；引导程序把 framebuffer 地址、尺寸、pitch、像素格式和
bpp 放进 boot info，内核据此初始化帧缓冲控制台。

同时默认添加 `-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0
-device usb-mouse,bus=xhci.0`。内核在 `ExitBootServices` 后自行重新初始化 xHCI、
枚举 HID 启动协议键盘（QEMU 固定在 port 5，高速度），并轮询中断 IN 端点；
因此 **Shell 同时接受 UART 和 USB 键盘输入**。设置 `USB=0` 可关闭 USB 设备
（此时 Shell 仍可从 UART 输入）。

HID 键盘报告（8 字节 boot report）被解码为 ASCII：字母、数字、常用标点、
Enter/Backspace/Tab/Space，支持 Shift。重复按键由「上次报告」比较过滤。

## 启动流程

1. **平台信息** — 打印固件厂商/UEFI 版本、当前 `satp`（该 OVMF 已运行在 MODE=10/Sv57）。
2. **RVA23 检测** — 从 EFI 配置表 GUID `b1b621d5-f19c-41a5-830b-d9152c69aae0`
   读取 FDT，解析 CPU 节点数、`riscv,isa`、`mmu-type`（`riscv,sv57`），并解码
   M/A/F/D/C/V/Zba/Zbb/Zbs 等扩展位。
3. **MP 与 GOP** — 尝试 `EFI_MP_SERVICES_PROTOCOL` 与 `EFI_GRAPHICS_OUTPUT_PROTOCOL`；
   本固件不提供 MP Services，CPU 数量由 FDT 提供。
4. **ELF 加载** — 通过 UEFI `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL` 从 ESP 读取 `kernel.elf`
   校验 ELF64 / `EM_RISCV` / `ET_EXEC`，按 `p_paddr`（要求 `p_vaddr == p_paddr`）用
   `AllocatePages(AllocateAddress, ...)` 装载，复制文件段并清零 BSS。
5. **Sv57 页表** — 用 `AllocatePages` 分配 3 页，构造
   `L4[0] → L3[0] → L2[0..511]`，共 512 个 1GB 大页，对 `0..512GB` 做恒等映射。
   因此 DRAM、CLINT、UART、PCI MMIO、EFI 映像、页表和栈都在映射范围内。
6. **内存映射交接** — 预先分配 map buffer，刷新 `GetMemoryMap` 并打印摘要。
7. **ExitBootServices** — EDK2 在第一次调用时会触发 `BeforeExitBootServices` 事件，
   可能使 MapKey 失效；因此按 Linux/GRUB 的做法循环 `GetMemoryMap → ExitBootServices`。
8. **切换与跳转** — 写 `satp = (10 << 60) | (root >> 12)`，执行 `sfence.vma` 与
   `fence.i`，然后 `kernel(a0 = boot_info 物理地址, a1 = BSP 栈顶)`。

### 关于 Sv57 PTE 编码（关键细节）

PTE 的 `PPN` 字段（bits `[53:10]`）始终是 `物理地址 >> 12`，与页大小无关；写入值即
`(paddr >> 12) << 10 == paddr >> 2`。大页只要求低位的 PPN 比特天然为 0，
**不是** `paddr >> 20`。例如 1GB 页 `paddr = 1<<30` 的 PTE 为 `0x10000000`，
而不是 `0x400`。本实现最初写成后者，导致切换 `satp` 后取指缺页。

## Handoff 协议

`a0` 指向的物理地址处是 `rva23_boot_info_t`（见 `bootloader/boot.h`），包含：

* magic / version / size
* 已安装的 `satp` 值、BSP hart id、CPU 数量、内核入口、BSP 栈顶
* EFI 内存映射的物理地址、字节数、描述符大小、MapKey
* FDT 物理地址、解码后的 ISA flags
* 可选 GOP framebuffer 参数

**Hart id 的获取**：S 模式不能直接读 `mhartid`（非法指令），且当前 OVMF 不提供
`EFI_MP_SERVICES_PROTOCOL` / FDT 配置表。引导程序改用 SBI HSM
（`sbi_hart_get_status`，EID `0x48534D`、FID 2）找出处于 `STARTED` 状态的 hart，
即当前执行的 boot hart，写入 `bi->hart_id`；同时用 SBI 探测有效 hart 数量作为
`bi->cpu_count` 的回退值。若 FDT/MP Services 可用，则以它们的信息为准。

### PCIe 枚举

`pcie` 命令直接访问 GPEX ECAM（QEMU virt 固定在 `0x30000000`），扫描
bus 0..7 / device 0..31 / function 0..7，读取 Vendor/Device ID、Class Code、
Header Type、Command 和 BAR0（支持 32/64 位 MEM 及 I/O BAR）。无需 UEFI PCI 协议。

```
Kernel# pcie
  PCIe ECAM @ 0x30000000
  BDF      Vendor:Device  Class       Hdr  Command  BAR0
  00:00.0  1B36:0008  bridge   00/00  00   0000    0000000000000000
  00:01.0  1B36:000D  serial   30/01  00   0007    0000000400000000
  2 device(s) found
```

### 块设备管理

`kernel/drivers/block/` 提供通用块设备管理层，以及 virtio-blk 与 PCIe NVMe
两个驱动。启动时 `block_init()` 初始化注册表：

* `virtio_blk_init()` 遍历 QEMU virt 的 virtio-mmio 总线（8 个槽位，基址
  `0x10001000`、步长 `0x1000`），探测 device id 2 的设备，完成特征协商与
  virtqueue 设置后注册。兼容 transitional（version 1，legacy 寄存器 +
  QueuePFN）和现代（version 2，QueueDesc/Driver/Device）布局；vring 使用
  4096 字节对齐（QEMU legacy 内部按此对齐，即使 QueueAlign 报告更小值）。
* `nvme_init()` 通过 ECAM 扫描 PCI class `0x010802` 的 NVMe 控制器，使能
  BAR0 MMIO，复位并重新初始化控制器（CC/CSTS、AQA/ASQ/ACQ），用 admin
  队列发送 IDENTIFY Namespace 获取容量与 LBA 格式，再创建 I/O 队列对
  （CREATE_IO_CQ / CREATE_IO_SQ，PRP 物理连续）。队列与 bounce buffer 均为
  页对齐静态内存，完成通过 CQE phase bit 轮询。注册为 `nvme0n1`。

块设备描述符提供统一的操作接口（`read_sectors`）与元数据（名称、类型、容量、
扇区大小），管理层提供 `block_count()` / `block_at()` / `block_by_name()` 查询。

`blk` 命令列出所有已注册的块设备，`blk read <name> <lba>` 用 bounce buffer
读取并打印一个 512 字节扇区的前 32 字节。示例：

```
Kernel# blk
  2 block device(s)
  name     type         sectors    sector
  vda      virtio-blk    131072       512
  nvme0n1  nvme         8388608       512
  usage: blk read <name> <lba>
Kernel# blk read vda 0
  vda LBA 0: EB 58 90 6D 6B 66 73 2E 66 61 74 00 02 ...
Kernel# blk read nvme0n1 0
  nvme0n1 LBA 0: AB AB AB AB ...
```

### ext4 文件系统

`kernel/fs/` 提供简易 ext4 支持。块设备层新增 `write_sectors`（virtio-blk 的
`VIRTIO_BLK_T_OUT` 与 NVMe 的 WRITE 命令），使 `mkfs` 可以直接在 NVMe 盘上建立文件系统。

`mkfs <dev> [mb]` 生成单块组 ext4：4KB 块、256 字节 inode、depth-0 extent 树、
`FILETYPE` 特性、无 journal/metadata-csum。默认 64 MiB，可指定大小。包含根目录、
`lost+found` 与示例文件 `README.txt`。生成结果可通过主机 `e2fsck -fn` 与
`debugfs` 验证（完全干净）。

`mount <dev>` 解析 superblock 与 group descriptor 建立挂载项；`mount` 不带参数
列出当前挂载；`umount [dev]` 卸载。`ls [path]` 遍历目录，`cat <path>` 读取文件。
支持 1K/2K/4K 块、128/256 字节 inode、extent 树与单级间接块。

```
Kernel# mkfs nvme0n1 64
  ext4: formatted nvme0n1: 16384 blocks x 4096 bytes (64 MiB)
Kernel# mount nvme0n1
  mounted nvme0n1 as ext4
Kernel# ls /
  inode       type  name
           2  dir   .
           2  dir   ..
          11  dir   lost+found
          12  file  README.txt
Kernel# cat /README.txt
RVA23 ext4 filesystem
Kernel# umount
  unmounted nvme0n1
```

### FAT32 文件系统

`kernel/fs/fat32.c` 为只读 FAT32 驱动，与 ext4 共用挂载表。`mount <dev>` 会先
尝试 FAT32（校验引导签名 `0x29` 与 `FAT32   ` 标识），再尝试 ext4；`mount`
输出会显示实际类型。支持 BPB 解析、FAT 簇链遍历、短名（8.3）与长文件名
（LFN 槽位重组）、大小写不敏感查找，以及目录列举和文件读取。

`blk read nvme0n1p1` 一类的分区名同样可用于 FAT32（例如直接挂载 ESP 所在的
`vda`）：

```
Kernel# mount vda
  mounted vda as FAT32
Kernel# mount
  vda: FAT32, 131072 sectors x 512 bytes, 129022 clusters
Kernel# ls /
  cluster     type  size        name
           3  dir            0  EFI
         127  file       69712  KERNEL.ELF
         265  file          30  HELLO.TXT
Kernel# cat /hello.txt
FAT32 test file
second line
Kernel# umount
  unmounted vda
```

### 从文件系统执行 ELF64 程序

`exec <path>` 从当前挂载的文件系统（ext4 或 FAT32）读取 ELF64 文件并执行。
`kernel/elfldr/elfldr.c` 校验 ELF 魔数、class/data/machine（EM_RISCV）、类型
`ET_EXEC` 与程序头，然后把每个 `PT_LOAD` 段复制到固定装入区
`0x83000000..0x84000000`（BSS 清零），执行 `fence.i` 后把入口当作
`int (*)(const elf_api_t *)` 调用。由于 Sv57 恒等映射已覆盖该区域，无需改页表。
内核通过一个 API 表（裁剪版 `putc` / `printf`）向客户程序提供输出能力，
返回值作为退出码打印。

示例程序 `user/hello.elf` 由 make 自动构建并复制到 ESP 根目录，无 libc、
无系统调用：

```
Kernel# mount vda
  mounted vda as FAT32
Kernel# exec /hello.elf
  exec: /hello.elf

  ---------------- ELF64 guest program ----------------
  Hello from a freestanding RISC-V ELF64 program!
  Running in S-mode with Sv57 identity paging.
  Arithmetic check: 6 * 7 = 42
  -----------------------------------------------------
    program exited with 42
```

### GPT 分区表

`kernel/drivers/block/gpt.c` 在启动时扫描所有整盘设备：读取 LBA 1 的 GPT
header（校验 `EFI PART` 签名、header CRC32、分区项数组 CRC32）并把每个有效
分区注册为独立块设备。分区设备的读写在父设备 LBA 上加上 `first_lba`偏移，
因此 `blk` / `mount` / `umount` / `mkfs` 都可以直接用分区名（如 `nvme0n1p1`、
`vda1`）。分区命名遵循 Linux 习惯：以字母结尾的盘直接加序号，以数字结尾的
盘加 `p` 再跟序号。

`part` 命令列出 GPT 分区（名称、从 1 起的序号、起始/结束 LBA、扇区数）与 GPT
元数据；`part init <dev>` 写入保护 MBR、主 GPT 与备份 GPT，并创建一个从 1 MiB
对齐、延伸到磁盘可用区末尾的分区（类型 GUID 为 Linux filesystem）。

分区增删改：
- `part add <dev> <start_lba> <end_lba>`：在第一个空闲项创建分区，范围须落在可用区且不与现有分区重叠。`end_lba = -1` 表示磁盘末尾（可用区末端向下对齐到 2048 扇区边界）。
- `part del <dev> <n>`：删除第 n 个分区。
- `part resize <dev> <n> <end_lba>`（或 `<start_lba> <end_lba>`）：调整范围，带同样的校验。

每次修改都会重算 entries CRC 与 header CRC，同时写回主/备份 GPT，并刷新块设备注册表
（删除的分区会从 `blk` 中消失）。生成结果可用主机 `sgdisk -v/-p` 校验（无问题）。

```
Kernel# part init nvme0n1
  GPT: created on nvme0n1, one partition LBA 2048..8386559
  partition    index    start LBA    end LBA      sectors
  nvme0n1p1           1         2048    8386559     8384512
  GPT: nvme0n1 usable LBA 34..8388574, 128 entries, 128 bytes

Kernel# part del nvme0n1 1
  GPT: deleted partition 1
Kernel# part add nvme0n1 2048 2099199
  GPT: added partition 1 at LBA 2048..2099199
Kernel# part add nvme0n1 2099200 4194303
  GPT: added partition 2 at LBA 2099200..4194303
Kernel# part resize nvme0n1 2 6291455
  GPT: resized partition 2 to LBA 2099200..6291455
Kernel# part resize nvme0n1 1 -1
  GPT: resized partition 1 to LBA 2048..8386559

Kernel# mkfs nvme0n1p2 32
  ext4: formatted nvme0n1p2: 8192 blocks x 4096 bytes (32 MiB)
Kernel# mount nvme0n1p2
  mounted nvme0n1p2 as ext4
```

### Sv57 页表管理

`mm.c` 在静态 BSS 页池中建立独立的 Sv57 根页表：以 1GB 大页恒等映射
`0..512GB`（保证现有代码/栈/MMIO 可访问），然后安装到 `satp`。提供：

* `mm_map(va, pa, size, flags)` / `mm_unmap(va, size)`：按 4KB 粒度增删映射，
  自动创建中间层页表，映射后执行 `fence rw,rw` + `sfence.vma`
* `mm_translate(va, &pa)`：五级页表遍历
* `mm_dump(va)`：打印 L4..L0 的 PTE 链

注：叶 PTE 需要置 A/D 位（bit 6/7），否则 QEMU 会拒绝访问新建映射。
Shell 的 `mm` 命令可演示（`mm info` / `mm test` / `mm map` / `mm walk` / `mm unmap`）：

```
Kernel# mm test
  translate -> 0x8024B000
  write/read via 1TB VA: 0xA5A5A5A5
```

### 内核 virtio-vga 驱动

`kernel/drivers/gpu/virtio_gpu.c` 在 `ExitBootServices` 后接管 virtio-vga：
扫描 PCI 配置空间的 virtio vendor capability（common/notify/ISR），协商
`VIRTIO_F_VERSION_1`，设置控制 virtqueue，发送 `GET_DISPLAY_INFO`。

**多 output 支持**：QEMU 的 virtio-vga 可分别配置每个输出的 `xres/yres`（当前
`Large` 与 `Small` 均为 1920x1080）。驱动遍历所有 output（最多
`VIRTIO_GPU_MAX_SCANOUTS`），优先使用 boot info `gop[]` 中每个输出的模式列表选择
分辨率，然后为每个输出发送 `RESOURCE_CREATE_2D`、`RESOURCE_ATTACH_BACKING`
（独立客户机 framebuffer）和 `SET_SCANOUT`（scanout id 与 resource id 对应）。
启动时把 **screen 0 用作 Shell 控制台**（`fbcon` 只注册 screen 0，字符回显只 flush
screen 0）；若存在 **screen 1**，则作为独立的图形示例屏：Shell 的 `draw` 命令调用
`virtio_gpu_draw_demo(1)` 按**当前屏幕分辨率**等比布局：蓝色矩形、绿色三角形和
青色线段随分辨率缩放（用 32 位整行填充），并 flush 到主机。例如 `res 1 800 600`
后再 `draw`，图形会自动适配 800x600 画布。
启动时打印输出数量及各输出分辨率：

```
  output      : 0 1920x1080
  output      : 1 1920x1080
  virtio-gpu  : ready (2D scanout) (2 output(s))
Kernel# draw
  graphics demo drawn on screen 1
```

`virtio_gpu_flush()` 遍历所有输出，`virtio_gpu_flush_primary()` 只刷新控制台屏。
不再依赖固件 GOP framebuffer。

分辨率以设备自身 `GET_DISPLAY_INFO` 报告的 `width/height/enabled` 为准，它直接
反映 QEMU 的 `outputs[].xres/yres`（固件 GOP 只给出默认 1280x800，`CMD_GET_EDID`
在此设备上返回错误）。`virtio_gpu.h` 中的 `VIRTIO_GPU_DEFAULT_*` 仅作为设备既不
报告 display info 也无 EDID 时的最后回退，值需与 `scripts/run-qemu.sh` 保持一致：

```
  output      : 0 1920x1080
  output      : 1 1920x1080
```

引导程序不再调用 `SetMode()`，保留固件当前模式；分辨率由驱动按设备报告决定。
驱动保存每个 output 从 boot info `gop[]` 获得的全部可用分辨率。Shell 的 `res`
命令可列出/选择：

```
Kernel# res 0
  screen 0: 22 mode(s), current 1920x1080
     0:   640 x  480
     2:   800 x  600
    21:  1920 x 1080 *
Kernel# res 0 800 600
  screen 0 set to 800x600
```

选择后驱动创建新的 2D resource、重设 backing 与 scanout，屏幕 0 同时更新 fbcon
几何；不在列表中的分辨率会被拒绝。

### SLUB 分配器

`kernel/slub.c` 实现了类 Linux SLUB 的动态内存分配器：

* 8 个 `kmalloc-*` size class（16 ~ 2048 字节），每个对应一个 `kmem_cache`
* 每个 slab 为一页 4KB，对象按 cache 大小切分，空闲对象首字存放下一个空闲对象指针（内嵌 freelist）
* slab 表按页地址索引，`kfree()` 无需传入 cache
* `amoswap.w` 自旋锁保证多 hart 并发安全
* 页来源为 `mm.c` 的通用页分配器；空 slab 释放回页池

Shell 的 `slab` 命令显示各 cache 的对象数/slab、slab 数与已用对象数；`slab test`
会分配 8 个对象、写入并释放其中 2 个以演示：

```
Kernel# slab test
  allocated 8 objects; first=0x8024EFC0 value=0x5A5A0000
  freed 2 objects
  cache        size   objs   slabs  used
  kmalloc-64     64     64      1     1
  ...
  pages used: 4
```

### 多核启动与任务调度

内核 handoff 检查通过后调用 `smp_start_all()`：用 SBI HSM `sbi_hart_start`
（EID `0x48534D`、FID 0）启动除当前 hart 之外的所有 hart，传入 `_ap_start`
作为 S 模式入口、boot info 物理地址作为 opaque。每个 AP 有独立 4 KiB 栈，
入口汇编安装与 BSP 相同的 Sv57 `satp`，然后进入任务调度循环。

任务队列由 `amoswap.w` 自旋锁保护，并维护未完成计数；Shell 的 `task` 命令一次性投递
若干演示任务，随后调用 `smp_wait_tasks()` 等待全部执行完成才返回（超时会打印提示）。
任务由先取到任务的 AP 执行。任务回调的第二个参数就是实际执行该任务的 hart id，
`demo_task` 会打印它，例如 `task 2 executed by hart 7`。输出用单独的自旋锁串行化。

## 内核简易 Shell

握手检查完成后，内核进入交互式 Shell（提示为 `Kernel# `）。输入来自 **UART0 或
USB 键盘**（两者任一有字符都会被读取）；输出同时送到串口和图形 framebuffer。
内置命令：

| 命令 | 说明 |
|------|------|
| `help` | 显示命令列表 |
| `info` | 显示 boot info、satp、hart/ISA 信息 |
| `satp` | 显示 satp、MODE、根页表 PPN |
| `csr <name>` | 读取 S 模式 CSR：`satp`、`sstatus`、`stvec`、`sepc`、`scause`、`stval`、`sie`、`sip`、`sscratch`、`time` |
| `time` | 读取 time CSR |
| `task` | 向 AP 投递任务，等待全部执行完成后返回 |
| `pcie` | 枚举 PCIe 设备（BDF、Vendor/Device、Class、BAR0） |
| `blk` | 查询块设备（名称/类型/容量/起始 LBA/扇区大小）；`blk read <name> <lba>` 读取一个扇区 |
| `part [dev]` | 列出 GPT 分区（1 起的序号）与元数据 |
| `part init <dev>` | 创建 GPT（含一个覆盖整盘的分区） |
| `part add <dev> <start> <end>` | 新增分区（LBA 范围，检查重叠；`end=-1` 表示磁盘末尾） |
| `part del <dev> <n>` | 删除第 n 个分区 |
| `part resize <dev> <n> <end> [start]` | 调整分区结束 LBA（可选起始；`end=-1` 表示磁盘末尾） |
| `mkfs <dev> [mb]` | 在块设备或 GPT 分区上格式化 ext4（默认 64 MiB） |
| `mount <dev>` / `mount` | 挂载 ext4 或 FAT32 设备/分区 / 列出当前挂载 |
| `umount [dev]` | 卸载设备 |
| `ls [path]` | 列出 ext4 目录（默认 `/`） |
| `cat <path>` | 打印文件内容（ext4/FAT32） |
| `exec <path>` | 从当前挂载的文件系统加载并执行 ELF64 程序 |
| `screen` | 列出所有屏幕及各自支持的分辨率 |
| `hart` | 输出所有 hart 的状态（SBI HSM 运行时状态 + FDT 信息） |
| `mem [idx\|all]` | 显示 EFI 内存映射（默认前 16 项；`all` 最多 256 项） |
| `fdt` | 解析并显示 FDT（model/compatible/CPU 数/riscv,isa/mmu-type/ISA flags） |
| `echo <text>` | 回显参数 |
| `clear` | 清屏（ANSI 转义序列） |
| `reboot` / `poweroff` | 通过 SBI SRST 复位（当前 OVMF 未实现 SRST，命令会打印错误；请用 QEMU monitor 的 `system_reset` 或 `Ctrl+A X`） |

### printf

内核实现了基于 `uart_putc()` 的轻量 `printf()`（输出同时镜像到串口和 framebuffer），
代码位于 `kernel/stdio.c` / `kernel/stdio.h`，`uart_putc()` 由 `kernel.c` 提供。
支持 `%%`、`%c`、`%s`、`%d`、`%i`、`%u`、`%x`、`%X`、`%p`、十进制宽度以及
`0` / `-` 标志和可选的 `l` 长度修饰。

字段对齐按本项目约定：

* `%5s`：**左对齐**，不足 5 列在右侧补空格 → `"abc  "`
* `%05s`：**右对齐**，不足 5 列在左侧补空格 → `"  abc"`（字符串不补 0）
* `%05d` / `%05u`：右对齐、补空格 → `"   42"`
* `%05x` / `%05X` / `%05p`：右对齐、**补 0** → `"0002a"`
* 超过宽度时不截断；`-` 标志始终左对齐

`0` 标志对十六进制/指针表示"零填充"，对字符串和十进制整数只表示"右对齐"。例如：

```
printf("[%5s][%05s]\r\n", "abc", "abc");   -> [abc  ][  abc]
printf("[%05d][%05x]\r\n", 42, 0x2a);      -> [   42][0002a]
```

交互示例：

```
RVA23# help
RVA23# satp
  satp = 0xA0000000000FF2D0
  MODE = 10  (Sv57, RVA23)
RVA23# fdt
  CPUs     : 8
  mmu-type : riscv,sv57
  ISA flags: 0x00000000000007FF
RVA23# mem 2
  [2] LoaderCode  phys 0x0000000080200000  pages 4  attr 0x000000000000000F
```

`hart` 命令通过 SBI HSM（`sbi_hart_get_status`，EID `0x48534D`、FID 2）逐个查询
hart 的运行时状态：`STARTED` / `STOPPED` / `START_PENDING` / `STOP_PENDING` /
`SUSPENDED` 等。若固件提供了 FDT 配置表，还会显示每个 hart 的 `status`、`mmu-type`
和 ISA flags；当前 QEMU 自带的 OVMF 不安装 FDT 配置表，因此命令会自动探测
hart 0..63 并只列出存在的 hart。示例：

```
RVA23# hart
  HART   SBI-HSM       FDT-status  MMU              ISA-flags  Note
  0     STOPPED         (no FDT)    -              --------
  1     STARTED         (no FDT)    -              --------  started
  ...
8 harts shown (probed via SBI HSM), 0 reported by bootloader
```

USB 键盘输入示例（在 QEMU monitor 里发送按键，图形窗口里直接敲键盘同理）：

```
(qemu) sendkey h-e-l-p-ret
RVA23# help
Built-in commands:
  ...
```

FDT 位于固件 BootServices 内存，退出引导服务后可能被回收；引导程序会把它拷贝到
`EfiLoaderData` 页并在 boot info 中传递新地址，因此 `fdt` 命令在 Shell 中仍然可用。

### 屏幕与分辨率枚举

引导程序在 `ExitBootServices` 前用 `EFI_GRAPHICS_OUTPUT_PROTOCOL` 遍历所有 GOP
输出（`LocateHandleBuffer(ByProtocol, ...)`），对每个屏幕调用 `QueryMode()` 收集
支持的分辨率/像素格式，并写入 boot info 的 `gop[]` 数组。若当前模式不是该屏幕
支持的最高分辨率（按像素面积比较），会调用 `SetMode()` 切到最高分辨率，并把切换后
的 framebuffer 信息交给内核作为默认控制台输出。内核的 `screen` 命令
列出屏幕数量、当前模式、全部模式，`*` 标记当前模式：

```
Kernel# screen

  2 screen(s) reported by firmware
  Screen 0: current 1920 x 1080, pitch 1920, format 1 (mode 22)
    supported modes (23):
       0:   640 x   480  pitch   640  fmt 1
      ...
      12:  1280 x   800  pitch  1280  fmt 1
      22:  1920 x  1080  pitch  1920  fmt 1  *
  Screen 1: ...
```

### 屏幕显示

帧缓冲控制台使用 `kernel/font.h` 中的 8x19 ASCII 点阵（源自 EDK2
`MdeModulePkg/Universal/Console/GraphicsConsoleDxe/LaffStd.c`），支持换行、退格、
滚动以及 `\x1b[2J` / `\x1b[H` 等控制序列。因此 `clear` 命令会同时清空串口终端和
QEMU 窗口。闪存中的 `fb_bpp` 与 `fb_format` 必须正确填写，否则内核会禁用图形控制台。

## 测试载荷输出

内核直接写 QEMU virt UART0 (`0x10000000`)，不依赖 UEFI 服务。成功时输出：

```
  satp     : 0xA0000000000FF2D0  MODE=10 (10 = Sv57)
  hart id  : 0  cpu count: 8  ISA flags: 0x00000000000007FF
  mem map  : 0x00000000FF2C9000  descriptors 77
    ...
  >>> BOOT HANDOFF SUCCESS (RVA23 + Sv57) <<<
```

已在 `SMP=2 MEM=2G` 与默认 `SMP=8 MEM=4G` 两种配置下验证通过。

## 自定义

* `BOOT_KERNEL_FILENAME`：编译时 `-D` 覆盖 ESP 中的内核文件名（默认 `kernel.elf`）。
* `kernel/linker.ld`：修改内核加载地址；须与 `LoadKernel` 中 `p_paddr` 对齐要求一致。
* `BuildSv57()`：若需更小的映射粒度，可改为 2MB/4KB 页，注意 PTE 仍用 `paddr >> 2`。

## 故障排查

* **Shell 不自动启动**：确认 ESP 中有 `startup.nsh`，且内容为 `FS0:` +  EFI 路径。
* **`ExitBootServices` 返回 Invalid Parameter**：通常是 MapKey 过期；本实现已加入重试。
* **切换 `satp` 后立即死机**：检查 PTE 编码（`paddr >> 2`）与根表 4KB 对齐。
* **内核无输出**：确认内核使用直接 UART0 输出，且 ELF 的 `p_paddr` 可分配。
