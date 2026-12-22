# Astra 各实验阶段说明

> [文档索引](README.md)

Astra 由 9 次循序渐进的实验构成：lab1~3 搭建基础设施，lab4~6 构建进程，lab7~9 构建文件系统并整合全系统。
本文按实验顺序记录每个阶段的功能、对应源码与验证方式。验证结果只记录真实运行得到的输出。
文中描述的是各实验完成时的做法，后来被拓展改变的地方见 [architecture.md](architecture.md) 与各拓展章节。

## 总览

| 阶段 | 主题 | 主要源码 |
| --- | --- | --- |
| lab1 | 机器启动、串口、printf | `boot/`, `arch/`, `lib/uart.c`, `lib/print.c` |
| lab2 | 自旋锁、物理页管理、内核页表 | `lock/`, `mem/pmem.c`, `mem/kvm.c` |
| lab3 | 中断与异常、PLIC、时钟 | `trap/` |
| lab4 | 第一个用户进程（proczero） | `proc/proc.c`, `trap/trampoline.S`, `user/initcode.c` |
| lab5 | 系统调用、用户虚拟内存 | `syscall/`, `mem/uvm.c`, `mem/mmap.c` |
| lab6 | 多进程：fork / wait / exit / sleep、调度 | `proc/`, `trap/timer.c` |
| lab7 | 文件系统(1)：磁盘与缓冲 | `fs/virtio.c`, `fs/bitmap.c`, `fs/buffer.c` |
| lab8 | 文件系统(2)：inode 与目录 | `fs/inode.c`, `fs/dentry.c` |
| lab9 | 文件系统(3)：文件、设备、exec | `fs/fs.c`, `fs/device.c`, `proc/exec.c`, `lib/console.c` |

## lab1 机器启动

- OpenSBI 以 S-mode 进入内核入口 `boot/entry.S`，为每个 hart 设置初始栈（`CPU_stack`，每核 4KB），再进入 `start()`
  关闭分页、把 hartid 存入 `tp`，最后调用 `main()`。
- 次级 hart 通过 SBI HSM 扩展（`arch/sbi.c` 的 `sbi_hart_start`）启动，入口为 `_entry_secondary`。
- `lib/uart.c` 驱动 16550 串口，`lib/print.c` 提供带锁的 `printf`（`%d %x %p %s %c`）、`panic`、`assert`。
- 内核入口 `main()` 中 boot hart 负责全局初始化，其余 hart 等待 `initialized` 标志后进入各自的每核初始化。

## lab2 内存管理初步

- `lock/spinlock.c`：带中断深度计数（`push_off/pop_off`）的自旋锁；`lock/sleeplock.c`：基于自旋锁和睡眠/唤醒的睡眠锁。
- `mem/pmem.c`：物理页分配器。可分配区域分成内核区（前 `KERN_PAGES = 1024` 页）与用户区两个 region，各自有空闲链表和锁，
  分配返回清零页；`pmem_free` 按地址有序插回并检查重复释放；`pmem_stat` 查询两个区域的剩余页数。
- `mem/kvm.c`：Sv39 页表基础函数（`vm_getpte` / `vm_mappages` / `vm_unmappages` / `vm_print`），内核页表对等映射内核代码数据、
  物理页区域、设备 MMIO（UART、PLIC、virtio），并为每个进程准备一页内核栈（`KSTACK(i)`，[拓展十五](extensions/15-network.md)改为两页）。

## lab3 中断与异常

- `trap/trap.S` 的 `kernel_vector` 保存/恢复现场并进入 `trap_kernel.c`；区分中断与异常，打印未预期 trap 的原因后 panic。
- `trap/plic.c`：PLIC 初始化，使能 UART 与 virtio 外部中断；`external_interrupt_handler` 按中断号分发。
- `trap/timer.c`：S-mode 不能访问 CLINT，时钟通过 `sbi_set_timer` 设置，每个 hart 各自重设下一次事件；
  启动核（`boot_hartid`）负责累加全局 `ticks` 并唤醒睡眠者（`timer_wait`）。

## lab4 第一个用户进程

- `proc/proc.c` 的 `proc_make_first` 创建 proczero：用户程序 `src/user/initcode.c` 被编译成平坦二进制，用 `xxd` 转成数组嵌入内核，
  运行时拷贝到用户地址 `0x1000`。
- 用户地址空间布局（自低向高）：不映射的第 0 页、代码数据、堆、mmap 区、用户栈、trapframe、trampoline。
- `trap/trampoline.S` 完成用户/内核页表与栈的切换（`user_vector` / `user_return`），trapframe 保存全部寄存器。

## lab5 系统调用与用户虚拟内存

- 系统调用经 `ecall` 进入 `trap_user_handler` → `syscall()`，按 `a7` 查跳转表；参数由 `arg_uint32/arg_uint64/arg_str/arg_fd` 读取。
- `mem/uvm.c`：`uvm_copyin / uvm_copyout / uvm_copyin_str` 在内核与用户空间之间拷贝数据。
  **增量改进**：对非法用户地址返回错误（-1）而不是 `assert`，系统调用据此返回失败。
- `sys_brk`（堆伸缩）、`sys_mmap` / `sys_munmap`（`mem/mmap.c` 管理 `mmap_region` 节点仓库，区域按地址有序并自动合并）。
- 用户栈在缺页时自动向下增长（`uvm_ustack_grow`）。

## lab6 多进程

- 进程表 `proc_list[N_PROC = 32]`，状态 `UNUSED / RUNNABLE / RUNNING / SLEEPING / ZOMBIE`，每个进程一把自旋锁。
- `proc_fork`（复制页表与 mmap 链、复制 trapframe 并让子进程返回 0）、`proc_exit`（孤儿过继给 proczero）、
  `proc_wait`（睡眠等待 ZOMBIE 子进程并回收）、`proc_sleep / proc_wakeup`、`proc_yield`。
- `proc_scheduler`：每个 hart 轮询进程表，`swtch.S` 切换内核上下文；用户态时钟中断触发抢占（`proc_yield`）。
- `sys_sleep` 基于 `timer_wait`。2 个 hart 同时调度。

## lab7 文件系统(1)：磁盘与缓冲

- `fs/virtio.c`：virtio-blk（MMIO，`0x10001000`，中断号 1）驱动，`virtio_disk_rw` 以 block（4KB）为单位读写，睡眠等待完成中断。
- 磁盘布局：`[superblock | inode bitmap | inode 区 | data bitmap | 数据区]`，`mkfs` 生成 5GB 的稀疏磁盘映像（`ftruncate`）。
- `fs/bitmap.c`：data/inode 位图的分配与释放（返回全局块号/inode 号，满则返回 -1）。
- `fs/buffer.c`：块缓冲。active / inactive 两条环形双向链表的 LRU：命中则移到 active 头部，未命中取 inactive 尾部为牺牲者；
  每个 buffer 一把睡眠锁、全局一把自旋锁；缓冲区物理页使用 `pmem_alloc_reserve` 申请，内核页紧张时从 LRU 链上的其他 buffer 回收页面（`buffer_freemem`）。
- 验证：`make run TEST=1`（读 superblock）、`TEST=2`（bitmap）、`TEST=3`（缓冲 LRU）——输出与课程给出的参考截图一致。

## lab8 文件系统(2)：inode 与目录

- `fs/inode.c`：64 字节磁盘 inode，`index[13]`（10 个直接、2 个一级间接、1 个二级间接，最大 4GB）；
  `inode_get / inode_create / inode_dup / inode_lock / inode_unlock / inode_put / inode_delete`；
  `inode_put` 在最后一个引用释放且 `nlink == 0` 时回收数据块与 inode；
  `inode_read_data / inode_write_data` 支持内核/用户缓冲区，写入后持久化 inode，数据流不允许出现空洞。
- `fs/dentry.c`：64 字节目录项（名字 60 字节 + inode 号），`dentry_search / create / delete`，路径解析 `path_to_inode / path_to_parent_inode`。
- 验证：`make run TEST=4~7` 为内核态自测（`fs/selftest.c`：inode、数据读写、目录项、路径）。
  TEST=4、6、7 的输出与参考截图一致；TEST=5（写入约 170MB 的大文件）结果一致，当时耗时数分钟（现在的版本连同编译约 30 秒，2026-12-22 实测）。

## lab9 文件系统(3)：文件、设备、exec

- **目录与路径**（`fs/dentry.c`）：`dentry_search_2`（按 inode 号反查名字）、`dentry_transmit`、`inode_to_path`（沿 `..` 回溯出绝对路径）、
  `path_create_inode`（创建文件/目录，目录自带 `.` 与 `..`）、`path_link`、`path_unlink`（空目录才能删，禁止删 `.` `..`，禁止对目录做硬链接）；
  路径解析支持相对路径（基于进程 `cwd`）。
- **文件层**（`fs/fs.c`）：全局 `file_table[128]`，`file_open`（含 `FILE_OPEN_CREATE` 与读写权限检查）、`file_close`、`file_read`、`file_write`、
  `file_lseek`、`file_dup`、`file_get_stat`；文件按 inode 类型分派到数据文件、目录、设备文件。
- **设备文件**（`fs/device.c`）：`/dev/stdin`（行缓冲）、`/dev/stdout`、`/dev/stderr`（前缀 `ERROR: `）、`/dev/zero`、`/dev/null`、`/dev/gpt0`（彩蛋）；
  `device_init` 启动时保证 `/dev` 及这些节点存在。
- **控制台**（`lib/console.c`）：在 UART 之上做行缓冲：回车提交一行，支持退格与 Ctrl-U；读者在行未提交时睡眠。
- **进程与文件**：进程持有 `open_file[10]` 与 `cwd`；proczero 在文件系统就绪后打开 fd 0/1/2；`fork` 继承（`file_dup` / `inode_dup`）；
  `proc_exit` 关闭所有文件并释放 cwd。
- **exec**（`proc/exec.c`）：先在全新页表上载入 ELF 的各个 LOAD 段（按段声明的 R/W/X 权限映射）并布置参数栈，全部成功后才释放旧地址空间，
  因此失败不会破坏调用者；返回时 `a0 = argc`、`a1 = argv`。
- **系统调用**：1~22 号按课程定义（见 `syscall/type.h`）；lab7 的磁盘/缓冲测试调用保留在 23~34 号。
- **增量改动**：系统调用在处理前先让 `epc` 步进 4（这样 exec 可以直接改写 `epc`）；用户态异常只终止出错进程（`proc_exit(-1)`）而不是让内核挂起。

### lab9 验证

`make run PROG=test_N`，在 QEMU 中实际运行：

| 测试 | 内容 | 结果 |
| --- | --- | --- |
| test_1 | stdin/stdout/stderr、`fprintf`、exec 传参（argc=4） | 通过，输出与参考截图一致 |
| test_2 | open/close/dup/fstat、read/write/lseek、get_dentries | 通过，输出与参考截图一致 |
| test_3 | mkdir/chdir/print_cwd（相对路径）、link/unlink | 通过，inode 号与参考截图一致 |
| test_4 | `/dev` 目录、`/dev/zero`、`/dev/null`、`/dev/gpt0` | 通过（free pages 数值因实现不同而不同） |
| test_5 | （Astra 自增）非法指针、fd 耗尽、目录边界、exec 失败、非法访存只杀自己 | （基础版本时为 28 项，审查阶段扩充到 37 项，提交前的第二轮审查扩充到 46 项，第三轮审查扩充到 47 项，见 [design.md](design.md)）全部通过 |

在 lab9 的整合改动之后，`TEST=1`、`TEST=3`、`TEST=4` 仍然得到与改动前相同的输出。
