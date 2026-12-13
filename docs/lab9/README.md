# Lab 9：文件系统之文件管理与全系统整合

这是最后一个实验。Lab8 做完时，内核能读写 inode、查目录和解析绝对路径，但这些能力只有内核自己能用。这次在上面加文件抽象和设备文件，让进程持有打开的文件和工作目录，能用 `exec` 运行磁盘上的 ELF 程序，最后把这些全部通过系统调用交给用户态。

说明：本次的框架同步、代码实现、测试和本报告是我委托 Claude Code 完成的。下面记录实际做过的改动、设计时的考虑、踩到的问题和实际运行得到的终端输出。运行环境是 WSL 中的 QEMU virt（2 hart）。开发板不在手边，VisionFive2 部分只做了编译链接检查。

## 1. 同步框架

从教师仓库 `lab9` 分支拿到 `console.c`、`device.c`、`exec.c` 骨架、用户库和四个测试程序、`user_test.ld`、新版 `mkfs`。其余有改动的文件做三方合并（以教师 `lab8` 为共同祖先），保留之前实验写好的实现。

两处需要手工处理：

- `Makefile` 合并时没有报冲突，但教师和我各有一套生成 `disk.img` 的规则，合并后两套并存。统一为一套，镜像放在 `target/$(PLATFORM)/mkfs/disk.img`。
- 系统调用号整体换成了教师的 1..22。Lab5～Lab7 的调试系统调用和它们冲突且不再使用，全部移除；Lab8 写在 `fs_init()` 里的内核内测试和 `FS_TEST` 开关也一并移除（它们假设 3 号 inode 空闲，现在这个位置是测试程序）。需要时可以切回 `lab8` 分支运行。

新版 `mkfs` 把 `test_1`～`test_4` 的 ELF 写进根目录（inode 1～4）。

## 2. 内存部分

`pmem_stat()` 在各自的锁内读取两个区域的空闲页数。`uvm_heap_grow()` 增加权限参数，内部固定附带 `PTE_U`，`sys_brk` 传入可读可写。

## 3. 目录与路径

- **相对路径**：`__path_to_inode()` 原来只接受以 `/` 开头的路径。现在相对路径从当前进程的 `cwd` 出发（`inode_dup` 一份引用），之后的逐级查找不变。
- **路径反查**：`inode_to_path()` 从某个目录沿 `..` 找到父目录，再用 `dentry_search_2()` 在父目录里按 inode 号找自己的名字，从缓冲区末尾向前拼接。`dentry_search_2()` 要跳过 `.` 和 `..`。目录已经被删除时查不到名字，返回失败。
- **创建**：`path_create_inode()` 在父目录锁内检查重名、申请 inode、建目录项。创建目录时还要建 `.` 和 `..`。
- **硬链接**：`path_link()` 先把 `nlink` 加一再建目录项，失败时回退；目录不允许链接。
- **解除链接**：`path_unlink()` 删目录项并减 `nlink`，实际回收由 `inode_put()` 完成。

父目录的 `nlink` 需要在创建子目录时加一。教师 README 没有写这一点，是从参考图里看出来的：`/dev` 建好后根目录显示 `nlink = 2`，而 `mkfs` 写入的初值是 1。

锁的顺序固定为先父后子。路径查找本身任何时刻只持有一把 inode 锁。另外两个边界：已经被删除但仍被某进程当作 `cwd` 的目录，不能再在里面创建东西；只有空目录可以删除。

## 4. 文件与设备文件

`file_t` 放在全局的 `file_table[128]` 里，`ref` 由 `lk_file_table` 保护，每个打开的 `file` 持有一个 inode 引用。`fork` 出来的父子进程指向同一个 `file_t`，所以共享读写偏移；偏移在 inode 锁内更新。

需要注意两点：

- `file_close()` 归零时要调用 `inode_put()`，它可能删除文件、读写磁盘，所以必须先放掉自旋锁。
- 读写设备文件前要先放掉 inode 锁。读 `stdin` 会睡到用户按回车，带着锁睡会让其他访问 `/dev/stdin` 的进程一起卡住。

`device_init()` 注册六个设备并在磁盘上补齐 `/dev`。按 stdin、stdout、stderr、zero、null、gpt0 的顺序创建，inode 号正好是 6～11，与参考图一致。

教师给的 `device_gpt0_write()` 直接用用户传来的长度写内核栈上的 128 字节数组，长度过大会踩栈，加了截断。

## 5. 进程与文件系统

`proc_t` 增加 `cwd` 和 `open_file[10]`。`proczero` 第一次运行时在 `fs_init()` 之后打开 0、1、2 号描述符并把 `cwd` 设为根目录；`fork` 时复制引用。

README 建议在 `proc_free()` 里释放这些资源，但 `proc_free()` 是在 `proc_wait()` 持有两把自旋锁时调用的，而关闭文件可能睡眠，会直接触发 `proc_sched` 的断言。所以放在了 `proc_exit()` 开头，此时还没有持任何锁；`proc_free()` 只清空指针。

## 6. exec

流程是：准备新的 trapframe 和页表 → 打开 ELF 并检查魔数 → 按 program header 载入各段 → 把参数压进新的用户栈 → 全部成功后才销毁旧地址空间。任何一步失败都只回收新资源，原进程继续运行。打开的文件和 `cwd` 保持不变。

这里遇到三个问题：

**段权限。** 教师给的 `prepare_heap()` 把所有段都映射成 `R|X`。用 `readelf` 看测试程序，有一个单独的 `RW` 段放 `.data` 和 `.bss`，`test_1` 的输入缓冲区就在里面。改为按 `ph.flags` 设置权限。同时补了几项检查：段地址递增、不超过堆上限、文件长度不足时返回失败而不是 `panic`。

**返回地址。** 原来 `trap_user_handler()` 在 `syscall()` 返回之后把 epc 加 4。`exec` 在系统调用里把 epc 设成了新程序入口，再加 4 就跳过了第一条指令。改为先加 4 再调用 `syscall()`，`proc_fork()` 里单独的 `+4` 随之删掉。

**trapframe 更换。** `p->tf->a0 = syscalls[num]();` 这种写法里，C 不保证 `p->tf` 在函数返回之后才求值，而 `exec` 会把旧 trapframe 释放掉。改为先把返回值存进局部变量。

另外在 `trap_user_return()` 里加了 `fence.i`。`exec` 通过数据访问写入指令，进程之后可能在任意 hart 上运行，真实硬件上需要同步指令缓存；QEMU 上即使没有这条指令一般也看不出问题。

## 7. 系统调用

新增 `exec` 到 `unlink` 共 14 个。用户传来的指针和字符串在使用前逐页检查权限，非法地址返回失败。原因是 `uvm_copyin/out` 遇到非法地址会直接 `assert`，不检查的话任何用户程序传个坏指针就能让内核停机。检查时顺带补齐尚未分配的栈页。

`sys_exec` 要先把路径和所有参数拷进内核，因为旧地址空间在 `exec` 中会被销毁。

原来 `brk`、`mmap`、`munmap` 和缺页处理里的调试打印会混进测试输出，删掉了。

## 8. 运行测试

`initcode.c` 默认运行 `test_1`：

```bash
make
```

运行其他测试需要改 `src/user/initcode.c` 里的 `path` 和 `arg0`，并从 `argv` 中去掉 `arg1`～`arg3`（连同它们的定义，否则 `-Werror` 会报未使用变量），这样输出才和参考图一致。

`test_1` 和 `test_4` 需要键盘输入。测试时我用脚本在提示符出现后送入文字。

### 测试 1：标准输入输出与 exec 传参

```text
run ./test_1 test_1 111 222 333

======== test start  ========

get 4 argument:
arg 0 = test_1
arg 1 = 111
arg 2 = 222
arg 3 = 333
INPUT: hello world
OUTPUT: hello world
ERROR: hello world

======== test sucess ========
```

与参考图一致。

### 测试 2：文件与目录操作

```text
run ./test_2 test_2

======== test start  ========

file root: type = dir, inum = 0, nlink = 2, size = 448, offset = 0
file ABC.txt: type = data, inum = 12, nlink = 1, size = 12390, offset = 12390
read data = 498:ABCDEFGHIJKLMNOPQRST 499:ABCDEFGHIJKLMNOPQRST 
directory root:
dentry 0: inum = 0, name = .
dentry 1: inum = 0, name = ..
dentry 2: inum = 1, name = test_1
dentry 3: inum = 2, name = test_2
dentry 4: inum = 3, name = test_3
dentry 5: inum = 4, name = test_4
dentry 6: inum = 5, name = dev
dentry 7: inum = 12, name = ABC.txt

======== test sucess ========
```

与参考图一致。根目录 `size = 448` 是 7 个目录项，`ABC.txt` 拿到 12 号 inode。

### 测试 3：mkdir、chdir、硬链接

```text
run ./test_3 test_3

======== test start  ========

current work directory = /
current work directory = /new_workdir
current work directory = /new_workdir/2025_12_22/19:00
read data = hello world!
file hello.txt: type = data, inum = 15, nlink = 2, size = 12, offset = 12
current work directory = /
directory root:
dentry 0: inum = 0, name = .
dentry 1: inum = 0, name = ..
dentry 2: inum = 1, name = test_1
dentry 3: inum = 2, name = test_2
dentry 4: inum = 3, name = test_3
dentry 5: inum = 4, name = test_4
dentry 6: inum = 5, name = dev
dentry 7: inum = 12, name = new_workdir
dentry 8: inum = 15, name = link.txt
directory root:
dentry 0: inum = 0, name = .
dentry 1: inum = 0, name = ..
dentry 2: inum = 1, name = test_1
dentry 3: inum = 2, name = test_2
dentry 4: inum = 3, name = test_3
dentry 5: inum = 4, name = test_4
dentry 6: inum = 5, name = dev

======== test sucess ========
```

与参考图一致。

### 测试 4：设备文件

```text
run ./test_4 test_4

======== test start  ========

directory dev:
dentry 0: inum = 5, name = .
dentry 1: inum = 0, name = ..
dentry 2: inum = 6, name = stdin
dentry 3: inum = 7, name = stdout
dentry 4: inum = 8, name = stderr
dentry 5: inum = 9, name = zero
dentry 6: inum = 10, name = null
dentry 7: inum = 11, name = gpt0
0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 
Q1: Hello
A1: Hi, I am gpt0!
Q2: Guess who I am
A2: Your procid is 2 and name is test_4.
Q3: How many free memory left
A3: We have 878 free pages in kernel space, 31353 free pages in user space!
Q4: Good job
A4: Thanks for your kind words!

======== test sucess ========
```

除空闲页数外与参考图一致。参考图是内核 909 页、用户 31352 页，这里是 878 和 31353。页数取决于页表、缓冲区等具体实现占了多少内存，我没有逐项对账。

## 9. 补充检查

教师用例基本只走正常路径。我另写了一个临时的 `test_5.c`（没有提交），135 项检查全部通过：

- `exec` 不存在的文件、目录、设备文件、非 ELF 文件、超过 32 个参数、坏指针，都返回 -1。
- 打开模式与类型不符、坏指针读写、越界 fd、fd 用尽，都返回失败。
- `lseek` 越界时停在 0 或文件末尾；父子进程共享偏移。
- 删除已打开的文件后仍能读，`fstat` 显示 `nlink = 0`。
- 非空目录不能删；已删除的目录里不能创建，`print_cwd` 返回失败。
- 在子目录里用相对路径 `exec` 一个硬链接；`exec` 后的程序使用数据段、`brk` 和 `mmap` 正常。
- 连续 40 轮 `fork` + `exec` + `exit`（含一次失败的 `exec`）前后，内核和用户空闲页数完全相同。

## 10. 开发板编译

`make build PLATFORM=vf2` 在教师框架状态下本身无法通过，因为 `KERNEL_BASE`、`UART_IRQ`、`NCPU`、`PLIC_SCONTEXT`、`INTERVAL` 等板级常量留给学生查手册填写。在临时副本里填入占位值后编译链接通过，说明本次代码没有引入 vf2 下的编译错误。占位值没有提交，也不能当作正确的板级参数。

上板前要注意：教师的 SD 卡驱动从卡的 0 号扇区开始读写，没有分区偏移，直接用启动卡会破坏分区表和启动分区。

## 11. 已知限制

- 用户程序发生无法处理的异常时，仍然沿用之前的做法停住，不会 `exit`，父进程会一直 `wait`。
- inode 缓存、物理页耗尽时仍然 `panic`；未知系统调用号也会 `panic`。
- 目录固定一个块，最多 64 项。
- 教师 `mkfs.c` 的 32 位偏移溢出仍在，`disk.img` 实际为 4 GiB。
- 没有测试多个进程并发创建、删除同一路径。
