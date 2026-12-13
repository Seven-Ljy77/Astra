# Lab 7：文件系统之磁盘管理

本次实验的目标是按教师 `README-teacher.md` 建立磁盘管理的基础设施：virtio 磁盘读写、块缓冲系统、超级块读入和 bitmap 管理。

说明：本次的框架同步、代码实现、测试和本报告是我委托 Claude Code 完成的。下面记录的是实际做过的改动和实际运行得到的终端输出。

## 1. 同步框架

从教师仓库 `lab7` 分支同步了说明、图片、`fs/` 与 `mkfs/` 骨架、新系统调用声明和测试程序。没有整文件覆盖的地方：

- 教师新增的系统调用占用 11～21 号，Lab5 保留的 `copyin/copyout/copyinstr` 原为 11～13，改到 22～24。
- `plic.c` 保留原有的 `volatile` 访问和 VisionFive2 分支，只增加磁盘中断。
- 教师 README 提到增加磁盘相关的 QEMU 参数，但下发的 `Makefile` 中没有，因此补充了 `mkfs` 编译、`disk.img` 生成和 virtio 设备挂载。

## 2. 磁盘驱动的接入

驱动 `virtio.c` 由教师提供，内核侧需要配合四处：

- `main.c`：启动核调用 `virtio_disk_init()`。
- `kvm.c`：内核页表映射 `VIRTIO_BASE`；`vm_getpte()` 收到 `NULL` 时使用内核页表（驱动要借此把内核栈地址翻译成物理地址）。
- `plic.c`：设置磁盘中断优先级并在每个 hart 上使能。
- `trap_kernel.c`：外设中断分派到 `virtio_disk_intr()`。

读写磁盘时进程会睡眠，所以超级块不能在 `main()` 里读。最早可用的时机是 `proczero` 第一次进入 `proc_return()`：释放进程锁后调用 `fs_init()`。

## 3. 缓冲系统

buffer 分在两条带头节点的双向循环链表上：`ref > 0` 的在活跃链表，`ref == 0` 的在非活跃链表。`lk_buf_cache` 保护链表、`block_num` 和 `ref`，每个 buffer 的睡眠锁保护数据。

- `buffer_get`：命中则移到活跃链表头部；未命中则回收非活跃链表尾部（最久未用），移到活跃链表尾部后读盘。
- `buffer_put`：先放睡眠锁，`ref` 减到 0 时移到非活跃链表头部。
- `buffer_freemem`：从非活跃链表尾部释放数据页，同时把 `block_num` 置回未使用，否则之后会命中一个没有数据的 buffer。

两个实现细节：

1. 未命中时要在释放 `lk_buf_cache` **之前**拿到睡眠锁。否则另一个进程可能命中这个 buffer 并抢先上锁，读到尚未载入的数据。此时 `ref` 原为 0，锁一定空闲，不会在持有自旋锁时睡眠。
2. 数据页从用户物理页区分配。内核区只有 1024 页，撑不住默认的 `32 * 512` 个缓冲块。因此测试输出中的物理地址与教师参考图不同。

## 4. bitmap 与系统调用

分配时逐个 bitmap 块扫描第一个 0 位，最后一个块只扫描有效范围；查找和置位在同一个 buffer 睡眠锁内完成。data bitmap 返回全局块号，inode bitmap 返回 inode 序号。

系统调用增加了参数检查：块号/inode 号越界返回 -1；`put/read/write` 只接受当前进程确实持有的 buffer 地址，不会直接解引用用户传来的任意指针。

测试 3 在栈上放了两个 4 KiB 数组，`read_block` 向尚未访问过的栈页写数据时，内核的 `copyout` 不会触发缺页，会直接断言失败。因此在复制前检查用户区间，缺少的合法栈页先补上。

## 5. 调试中遇到的问题

- **头文件被 `#pragma once` 吞掉。** `proc/mod.h` 加上 `fs/mod.h` 后，内容与 `syscall/mod.h` 完全相同。GCC 会把内容和修改时间都相同的两个文件当成同一个，在新复制出来的目录里编译报 `implicit declaration of function 'proc_fork'`，原目录却能通过。给 `proc/mod.h` 加注释区分后解决。
- **调度打印刷屏。** Lab6 为观察调度加的 `proc %d is running` 每次切换都会输出，会淹没本次测试结果，本分支删除。

## 6. 测试结果

环境：QEMU virt，2 hart。`make` 默认会清理后重新生成磁盘镜像。

测试 2、3 需要在 `src/user/initcode.c` 中切换到对应用例，并把 `src/kernel/fs/type.h` 的 `N_BUFFER` 改为 `N_BUFFER_TEST`。仓库中保留的是测试 1 和默认的 `N_BUFFER`。以下输出省略了 OpenSBI 启动信息，测试 2、3 同时省略了磁盘布局。

### 测试 1：读取超级块

```text
disk layout information:
1. super block:  block[0]
2. inode bitmap: block[1 - 2]
3. inode region: block[3 - 1026]
4. data bitmap:  block[1027 - 1066]
5. data region:  block[1067 - 1311786]
block size = 4096 Byte, total size = 5124 MB, total inode = 65536

hello, world!
```

### 测试 2：bitmap 申请与释放

```text
data bitmap alloced bits:
1067 1068 1069 1070 1071 1072 1073 1074 1075 1076 1077 1078 1079 1080 1081 1082 1083 1084 1085 1086 over!

data bitmap alloced bits:
1068 1070 1072 1074 1076 1078 1080 1082 1084 1086 over!

data bitmap alloced bits:
over!

inode bitmap alloced bits:
0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 over!

inode bitmap alloced bits:
over!
```

分配到 1067～1086 共 20 个数据块；释放下标为偶数的块后剩 10 个，全部释放后为空；inode 0～19 的申请与释放同样正确，与 `picture/test-2.png` 一致。另用默认的 `N_BUFFER` 运行过一次，结果相同。

### 测试 3：缓冲读写与 LRU

```text
page fault occurred ! trap id = 15
unstack_page : 1 -> 2
state-1 buffer_cache information:
1.active list:
over!
2.inactive list:
buffer 0(ref = 0): page(pa = 0x80615000) -> block[0]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
buffer 6(ref = 0): page(pa = 0x0) -> block[-1]
buffer 5(ref = 0): page(pa = 0x0) -> block[-1]
buffer 4(ref = 0): page(pa = 0x0) -> block[-1]
buffer 3(ref = 0): page(pa = 0x0) -> block[-1]
buffer 2(ref = 0): page(pa = 0x0) -> block[-1]
buffer 1(ref = 0): page(pa = 0x0) -> block[-1]
over!

state-2 buffer_cache information:
1.active list:
over!
2.inactive list:
buffer 1(ref = 0): page(pa = 0x80617000) -> block[5000]
buffer 0(ref = 0): page(pa = 0x80615000) -> block[0]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
buffer 6(ref = 0): page(pa = 0x0) -> block[-1]
buffer 5(ref = 0): page(pa = 0x0) -> block[-1]
buffer 4(ref = 0): page(pa = 0x0) -> block[-1]
buffer 3(ref = 0): page(pa = 0x0) -> block[-1]
buffer 2(ref = 0): page(pa = 0x0) -> block[-1]
over!
page fault occurred ! trap id = 15
unstack_page : 2 -> 3
write data: ABCDEFGH
read data: ABCDEFGH

state-3 buffer_cache information:
1.active list:
over!
2.inactive list:
buffer 2(ref = 0): page(pa = 0x80615000) -> block[5000]
buffer 1(ref = 0): page(pa = 0x0) -> block[-1]
buffer 0(ref = 0): page(pa = 0x0) -> block[-1]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
buffer 6(ref = 0): page(pa = 0x0) -> block[-1]
buffer 5(ref = 0): page(pa = 0x0) -> block[-1]
buffer 4(ref = 0): page(pa = 0x0) -> block[-1]
buffer 3(ref = 0): page(pa = 0x0) -> block[-1]
over!

state-4 buffer_cache information:
1.active list:
buffer 2(ref = 1): page(pa = 0x80615000) -> block[5000]
buffer 3(ref = 1): page(pa = 0x80618000) -> block[5003]
buffer 4(ref = 1): page(pa = 0x80619000) -> block[5007]
buffer 5(ref = 1): page(pa = 0x8061a000) -> block[5002]
buffer 6(ref = 1): page(pa = 0x8061b000) -> block[5004]
over!
2.inactive list:
buffer 1(ref = 0): page(pa = 0x0) -> block[-1]
buffer 0(ref = 0): page(pa = 0x0) -> block[-1]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
over!

state-5 buffer_cache information:
1.active list:
buffer 3(ref = 1): page(pa = 0x80618000) -> block[5003]
buffer 5(ref = 1): page(pa = 0x8061a000) -> block[5002]
over!
2.inactive list:
buffer 6(ref = 0): page(pa = 0x8061b000) -> block[5004]
buffer 2(ref = 0): page(pa = 0x80615000) -> block[5000]
buffer 4(ref = 0): page(pa = 0x80619000) -> block[5007]
buffer 1(ref = 0): page(pa = 0x0) -> block[-1]
buffer 0(ref = 0): page(pa = 0x0) -> block[-1]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
over!

state-6 buffer_cache information:
1.active list:
buffer 3(ref = 1): page(pa = 0x80618000) -> block[5003]
buffer 5(ref = 1): page(pa = 0x8061a000) -> block[5002]
over!
2.inactive list:
buffer 6(ref = 0): page(pa = 0x0) -> block[-1]
buffer 2(ref = 0): page(pa = 0x0) -> block[-1]
buffer 4(ref = 0): page(pa = 0x0) -> block[-1]
buffer 1(ref = 0): page(pa = 0x0) -> block[-1]
buffer 0(ref = 0): page(pa = 0x0) -> block[-1]
buffer 7(ref = 0): page(pa = 0x0) -> block[-1]
over!
```

写入块 5000、释放缓存后重新读出 `ABCDEFGH`；state-1～6 中两条链表的顺序、`ref` 和数据页释放情况与 `picture/test-3(1).png`、`test-3(2).png` 一致。输出中的 `page fault` 是用户栈按需增长。

### 回归

用 Lab6 的首进程打印程序运行，仍输出 `proczero: hello world!`。Lab6 的 fork、wait、sleep 测试本次没有重跑。

## 7. 已知限制

- 教师的 `mkfs.c` 计算偏移时发生 32 位溢出，镜像实际为 4 GiB，小于超级块中的 5124 MB。本次测试用不到超出的部分，未修改。
- 未测试：bitmap 耗尽、缓冲块耗尽、多进程并发访问磁盘。
- SD 卡驱动 `sdio.c` 只参与编译，未接入缓冲层，也未做实板验证。
