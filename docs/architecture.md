# Astra 架构总览

> [文档索引](README.md)

本文从整体上说明 Astra 由哪些模块组成、它们之间如何调用，以及启动、地址空间、系统调用、文件系统这几条主线。
各模块的实现细节见 [labs.md](labs.md)（基础版本）与 [extensions/](README.md#拓展改造)（拓展）。本文中的常量都摘自源码，修改源码时请一起更新。

## 1 分层结构

```mermaid
flowchart TB
    subgraph U["用户态 (U-mode)"]
        direction LR
        SH["sh / vim / ls cat grep ...<br/>src/user"]
        GCC["gcc 编译器、python 解释器<br/>src/user/gcc、src/user/python"]
        LIBC["系统调用封装 syscall.c<br/>磁盘上的 libc.c"]
        TEST["test_1 ~ test_24"]
    end

    subgraph K["内核 (S-mode)"]
        direction TB
        TRAP["trap：trampoline / 用户与内核 trap / PLIC / 时钟"]
        SYS["syscall：系统调用分发与参数读取"]
        subgraph CORE[" "]
            direction LR
            PROC["proc：进程、MLFQ 调度、exec、信号"]
            MEM["mem：物理页、内核/用户页表、COW 与懒分配、mmap"]
            FS["fs：文件 → inode/目录 → 日志 → buffer → virtio，管道、设备文件"]
            NET["net：virtio 网卡、套接字"]
        end
        LIB["lib：uart、console、printf、字符串"]
        LOCK["lock：自旋锁、睡眠锁"]
        RUST["rust：no_std 静态库（ELF 校验、网络协议栈、kprintln!）"]
    end

    HW["QEMU virt：OpenSBI、UART 16550、PLIC、virtio-blk、virtio-net、2 个 hart"]

    U -- "ecall" --> TRAP
    TRAP --> SYS --> CORE
    PROC --> RUST
    NET --> RUST
    NET -- "MMIO / 中断" --> HW
    CORE --> LIB
    CORE --> LOCK
    FS -- "MMIO / 中断" --> HW
    LIB -- "MMIO / 中断" --> HW
    TRAP -- "SBI 调用：定时器、IPI、启动 hart" --> HW
```

| 目录 | 职责 | 主要文件 | 来源阶段 |
| --- | --- | --- | --- |
| `src/kernel/boot` | 入口、清 BSS、每核初始栈 | `entry.S` `start.c` | lab1 |
| `src/kernel/arch` | CSR 读写、SBI 调用（HSM、TIME、IPI、SRST） | `method.h` `sbi.c` | lab1 |
| `src/kernel/lib` | 串口、终端（控制台与伪终端：行模式/原始模式、前台进程组，`pty.c`）、`printf`、panic 与调用栈 | `uart.c` `console.c` `pty.c` `print.c` `panic.c` | lab1、lab9、拓展二/七/十八 |
| `src/kernel/lock` | 自旋锁（中断嵌套计数）、睡眠锁 | `spinlock.c` `sleeplock.c` | lab2 |
| `src/kernel/mem` | 物理页与引用计数、内核页表、用户页表、缺页处理、mmap 区域、可共享的地址空间对象与跨核 TLB 刷新 | `pmem.c` `kvm.c` `uvm.c` `mmap.c` `mm.c` | lab2、lab5、拓展一/十/十二 |
| `src/kernel/trap` | trampoline、用户/内核 trap 处理、PLIC、时钟 | `trampoline.S` `trap.S` `trap_user.c` `trap_kernel.c` `plic.c` `timer.c` | lab3、lab4 |
| `src/kernel/proc` | 进程表、fork/exit/wait、睡眠与唤醒、调度器、exec、信号、线程与 futex | `proc.c` `sched.c` `exec.c` `signal.c` `thread.c` `swtch.S` | lab4~6、lab9、拓展三/四/七/十一/十二 |
| `src/kernel/syscall` | 系统调用表与参数读取 | `syscall.c` `sysfunc.c` | lab5 起 |
| `src/kernel/fs` | 磁盘驱动、块缓冲、日志、位图、inode、目录、文件表、设备、管道 | `virtio.c` `buffer.c` `log.c` `bitmap.c` `inode.c` `dentry.c` `fs.c` `device.c` `pipe.c` | lab7~9、拓展二/九/十/十三 |
| `src/kernel/net` | 网卡驱动、套接字与内核其他部分的连接 | `virtio_net.c` `net.c` | 拓展十五 |
| `src/kernel/rust` | Rust 部分：ELF 解析、网络协议栈、输出与 panic 桥接 | `src/elf.rs` `src/net/` `src/console.rs` | 拓展五/六/十五 |
| `src/user` | initcode、公共代码（`lib/`）、装到磁盘 `/bin` `/sbin` `/usr/bin` `/test` 的程序（`bin/` `sbin/` `usr.bin/` `test/`） | `initcode.c` `lib/syscall.c` `lib/thread.c` `bin/sh.c` `usr.bin/vim.c` `test/test_*.c` | lab4 起、拓展二/四/七/九/十一/十二/十五/十七/十八/十九 |
| `src/user/gcc` | C 编译器：预处理、词法、语法、代码生成、汇编器、ELF 输出 | `cpp.c` `lex.c` `parse.c` `codegen.c` `float.c` `asm.c` `elf.c` | 拓展八 |
| `src/user/python` | Python 解释器：语法分析、字节码虚拟机、对象与内置函数、垃圾回收 | `parse.c` `compile.c` `vm.c` `object.c` `gc.c` | 拓展十六 |
| `src/user/sysroot` | 磁盘上的头文件、C 库、示例、Python 标准库、网页编辑器的页面、`astracode` 的配置模板、编译器与解释器的测试 | `usr/include/` `usr/lib/libc.c` `usr/lib/libm.c` `usr/lib/python/` `usr/share/code/` `etc/` `home/demo/` `test/gcctest/` `test/pytest/` | 拓展八/十六/十七/十八/十九 |
| `src/mkfs` | 在宿主机上生成磁盘映像；检查磁盘一致性 | `mkfs.c` `fsck.c` | lab7 起、拓展二/八/九 |
| `tools` | 宿主机上的代理，把 `astracode` 的 HTTP 请求转成 HTTPS；不放进磁盘映像 | `astracode_proxy.py` | 拓展十九 |

## 2 启动流程

```
OpenSBI (M-mode)
  └─ boot/entry.S  _entry            S-mode, 关中断; 主核清 BSS, 记录 boot_hartid, 设置 CPU_stack
       └─ boot/start.c  start()      关闭分页, hartid 写入 tp
            └─ main.c  main()
                 ├─ 主核: print_init → [rust_init] → pmem_init → kvm_init → mmap_init
                 │        → virtio_disk_init → trap_kernel_init (PLIC、系统时钟)
                 │        → proc_init → proc_make_first (第一个进程, 运行 initcode)
                 │        → initialized = 1 → sbi_hart_start 启动其余 hart (入口 _entry_secondary)
                 ├─ 其余核: 等待 initialized
                 └─ 每个核: kvm_inithart (开启分页) → trap_kernel_inithart → timer_init
                            → proc_scheduler()  (永不返回)
```

第一个进程（proczero）第一次返回用户态之前，在 `proc_return()` 里调用 `fs_init()`：读超级块、初始化各级缓存、重放日志中已提交的事务、确保 `/dev` 下的设备文件存在，再为自己打开 fd 0/1/2 并把根目录设为工作目录。文件系统初始化要读磁盘、会睡眠，所以只能放在进程上下文中做。
之后它运行 `initcode`：先 `fork` 出 `/sbin/update`（每 0.5 秒提交一次文件系统日志，[拓展九](extensions/09-fs-log.md)），再 `fork` 出子进程 `exec` 启动 shell（或 `make run PROG=...` 指定的程序），自己循环调用 `wait`：回收到这个程序时打印 `test sucess / test fail`，回收到过继给它的孤儿进程时直接丢弃，没有子进程时睡眠（[拓展四 4.7 节](extensions/04-proc-mgmt.md)）。

## 3 地址空间

### 3.1 物理内存（QEMU `-m 130M`）

```
0x8000_0000  OpenSBI
0x8020_0000  KERNEL_BASE   内核代码 (.text, 只读可执行)
             KERNEL_DATA   内核数据 (.rodata .data .bss, 含 buffer 节点表、进程表等静态数组)
             ALLOC_BEGIN   ┬ 内核页区: KERN_PAGES = 1024 页 (4MB) —— 页表、trapframe、内核栈、管道、exec 缓冲、buffer 的数据页 (不够时借用户页)
                           ┴ 用户页区: 其余页面 —— 用户数据页; 每页一个引用计数 (COW 共享)
             ALLOC_END = KERNEL_BASE + 128MB
```

两个区域各自用一条空闲页链表管理（`mem/pmem.c`），空闲页的前 8 字节就是链表指针。
任何一个区域用完都不会让内核 panic：系统调用返回 -1，缺页时只终止申请不到内存的进程；内核页用完时先让 buffer 交还不活跃的页面（[拓展十](extensions/10-oom.md)）。

### 3.2 内核虚拟地址空间（`mem/kvm.c`）

- `KERNEL_BASE ~ ALLOC_END` 与 MMIO（UART `0x1000_0000`、磁盘 `0x1000_1000`、网卡 `0x1000_2000`、PLIC `0x0c00_0000`）都是**恒等映射**，所以内核可以直接用物理地址访问任何页。
- `TRAMPOLINE`（`VA_MAX - 4KB`）映射 `trampoline.S` 所在的页。
- 每个进程槽位 `i` 的内核栈映射在 `KSTACK(i) = TRAPFRAME - (i + 1) × 12KB`，映射两页，下面空出一页作为保护页，栈溢出会立即缺页。

### 3.3 用户虚拟地址空间（`mem/type.h`，`VA_MAX = 2^38`）

```
VA_MAX - 4KB   TRAMPOLINE        与内核页表映射同一物理页 (只有内核可访问)
VA_MAX - 8KB   TRAPFRAME         主线程的 trapframe (槽位 0)
               其余线程的 trapframe  共 16 个槽位, 每个一页, 向下排列 (拓展十二)
USTACK_TOP     ─────────
               ↓ 主线程用户栈    从 USTACK_TOP 向下, 缺页时按需增长 (其他线程的栈在 mmap 区域)
                                 与上面的槽位合计不超过 16MB
MMAP_END       ─────────
               mmap 区域         [MMAP_BEGIN, MMAP_END) 共 64MB, 懒分配
MMAP_BEGIN     ─────────
               ↑ 堆              brk 向上增长, 懒分配
               程序映像          .text .rodata .data .bss (exec 时载入)
0x1000         USER_BASE
0x0            不映射            空指针访问会触发缺页并终止进程
```

fork 时数据页不复制，父子共享并标记为 `PTE_COW`；堆、mmap、栈的页面在第一次访问时才分配。两者都由 `uvm_fault()` 统一处理（[拓展一](extensions/01-cow-lazy.md)）。

## 4 一次系统调用的路径

```
用户程序  ecall (a7 = 系统调用号, a0~a5 = 参数)
  → trampoline.S  user_vector      保存用户寄存器到 TRAPFRAME, 切换到内核页表和内核栈
  → trap_user.c  trap_user_handler()
        scause = 8   系统调用  → syscall.c  syscall()  按 a7 查表调用 sys_xxx(), 返回值写回 a0
        scause = 13/15 缺页    → uvm_fault()  COW / 懒分配; 失败则终止进程
        scause = 9   外部中断  → PLIC: UART 输入 或 virtio 完成
        scause = 5   时钟中断  → sched_tick(): 时间片用完则让出 CPU
        scause = 1   软件中断  → 其他核发来的 IPI: 有更高优先级的进程就绪
  → trap_user_return()
        signal_deliver()             有待处理信号则在用户栈上建立信号帧 (拓展七)
  → trampoline.S  user_return      切回用户页表, 恢复寄存器, sret
```

内核读写用户内存一律通过 `uvm_copyin / uvm_copyout / uvm_copyin_str`：它们逐页检查用户页表的权限，遇到懒分配页或 COW 页时先调用 `uvm_fault()`，地址非法时返回 -1，而不是让内核出错。
系统调用号的完整列表见 `src/user/lib/syscall_num.h`（1~73；其中 23~34 是 lab7 测试用的块/缓冲区接口，只在 `make run TEST=1~7` 时提供）。
会修改磁盘的系统调用在分发处包在一个文件系统操作（`begin_op / end_op`）里，见[拓展九 9.5 节](extensions/09-fs-log.md)。

## 5 进程与调度

- 进程表是静态数组 `proc_list[N_PROC]`（`N_PROC = 32`），状态为 `UNUSED → RUNNABLE ⇄ RUNNING → SLEEPING / ZOMBIE`，以及作业控制的 `STOPPED`（[拓展十一](extensions/11-job-control.md)）。每个表项是一个线程：同一进程的线程共用引用计数的 `mm_t`（地址空间）与 `files_t`（打开文件表、工作目录），线程组信息记在组长上（[拓展十二](extensions/12-threads.md)）。
- 每个核运行一个 `proc_scheduler()` 循环：从 MLFQ 中取出进程，用 `swtch` 切换到它的内核上下文；进程通过 `proc_sched()` 切回调度器。
- 调度策略（`proc/sched.c`，[拓展三](extensions/03-mlfq.md)）：4 级队列，用完时间片降级（同一级内累计用时，睡眠不刷新），睡眠后保持级别并放到队头，被抢占的也回到队头，周期性提升；唤醒高优先级进程时用 IPI 通知正在运行低优先级进程的核；没有进程可运行时执行 `wfi`。编译时加 `SCHED=rr` 可换回基础版本的轮转调度。
- 时钟中断每 `INTERVAL = 1e6` 个周期一次（约 0.1 秒，一个"滴答"），只有启动核（`boot_hartid`）累加全局滴答数。
- 睡眠与唤醒使用 xv6 风格的 `proc_sleep(chan, lock) / proc_wakeup(chan)`；信号（[拓展七](extensions/07-signal.md)）可以打断可中断的等待，这些等待使用 `proc_sleep_intr`，在进程锁内检查信号再睡下，不会漏掉同时到来的信号（[7.12 节](extensions/07-signal.md)）。

### 5.1 浮点现场

内核本身不使用浮点指令，所以陷入内核时不保存 f0~f31 和 fcsr，它们一直留在寄存器里；`trapframe` 和 `trampoline.S` 也不用改。需要处理的是换进程运行和内核要读写这些值的时候（`proc/proc.c` 的 `fpu_save / fpu_restore / fpu_reset`，存取寄存器的汇编在 `proc/fpu.S`）：

| 时机 | 处理 |
| --- | --- |
| 离开 CPU（`proc_sched`） | `sstatus.FS` 为 Dirty（上次装入之后改过）才存到 `p->fpu`，并记下 `fpu_in_mem` |
| 返回用户态（`trap_user_return`） | `fpu_in_mem` 为真时重新装入，把 `FS` 设为 Clean。进程可能换了核，原来那个核的寄存器也可能被别的进程用过，所以只要离开过 CPU 就要装入 |
| `fork`、`clone` | 先 `fpu_save`，再复制给子进程或新线程 |
| `exec`、新进程 | 清零 |
| 信号投递、`sigreturn` | 存进 sigframe、从 sigframe 恢复 |

`sstatus.FS` 由硬件维护：用户程序写浮点寄存器之后它从 Clean 变成 Dirty。因此不用浮点的进程切换时不需要保存，只有装入的开销。由 `test_11` 检查（[7.10 节](extensions/07-signal.md)）。

### 5.2 指令缓存

RISC-V 不保证取指令能看到此前写入内存的代码：一个物理页原来放着别的程序的代码，`exec` 重新分配它并写入新代码之后，某个核的指令缓存里可能还是旧的。`fence.i` 只对执行它的核有效，而新程序可能在任何一个核上运行。
所以每次写入代码（`exec`，以及复制可执行的写时复制页）把全局的代数加 1（`icache_code_written`），每个核返回用户态之前发现自己落后就执行一次 `fence.i`（`icache_sync`），不必在 `exec` 时打断其他核。QEMU 会自己发现代码被修改，缺少 `fence.i` 也不出错，因此这一项**没有能观察到差别的测试**，依据是指令集手册；回归测试只说明它没有带来错误。

## 6 文件系统

### 6.1 层次

```
系统调用   sys_open / sys_read / sys_write / sys_pipe ...     syscall/sysfunc.c
文件层     file_t (N_FILE = 128): 数据文件、目录、设备、管道   fs/fs.c  fs/pipe.c  fs/device.c
路径与目录 path_to_inode, dentry_search/create/delete, rename   fs/dentry.c
inode 层   inode_t 缓存 (N_INODE = 256), 块映射, 读写数据     fs/inode.c
分配       inode 位图 / 数据块位图, 空闲计数                  fs/bitmap.c
日志       begin_op/end_op, log_write, 提交与启动时重放       fs/log.c
块缓冲     buffer_t (最多 16384 个), 哈希查找 + 双链表 LRU    fs/buffer.c
驱动       virtio-blk (MMIO, 中断完成)                        fs/virtio.c
```

锁：inode 与 buffer 各有一把睡眠锁保护内容，缓存表本身由自旋锁保护；会读写磁盘的操作都不能在持有自旋锁时进行。

### 6.2 磁盘格式（块大小 4KB）

```
块 0        超级块 (magic 0x12341234, 各区域的起始块号与块数)
            inode 位图
            inode 区   每个 inode_disk 64 字节: type major minor nlink size index[13]
            数据块位图
            数据区
            日志区     128 块: 日志头 (提交记录, 带校验和) + 127 个日志数据块
```

- `index[0..9]` 直接映射（40KB），`index[10..11]` 一级间接（+8MB），`index[12]` 二级间接。
- 目录的数据是一串 64 字节的目录项（名字最长 59 字节），和普通文件一样通过 `index[]` 找到各个块，目录项不跨块。`size` 是用到过的范围：前面的块都已分配，其中名字为空的槽位是空闲的，新目录项优先复用。删除目录项不缩小目录，整个目录删除时才归还所有块。课程框架的做法是目录只占一个块（最多 64 项），本项目改为多块；内核（`fs/dentry.c`）、`mkfs` 和 `fsck` 按同一布局处理。`sys_get_dentries` 仍然一次从头返回，缓冲区装不下的部分不返回，所以 `ls` 和 shell 补全按目录的 `size` 申请缓冲区。
- 打开文件时除了创建、读、写，还有两个标志（本项目增加，课程框架没有）：
  - `OPEN_TRUNC`（0x08）：清空数据文件，归还数据块，inode 不变，所以硬链接看到的仍是同一份内容。要求同时可写；对目录和设备不起作用；`open` 分配到 fd 之后才清空，fd 用完导致的失败不会丢内容。
  - `OPEN_APPEND`（0x10）：每次写入前在 inode 锁内把位置移到末尾。一次不超过 32KB 的写入整段追加，多个进程同时写同一个文件不会互相覆盖；更大的写入分成多个事务，段与段之间可能插入别人的内容。
  - 文件里不能有空洞：别的打开者清空文件后，位置超过末尾的 fd 再写入时接在末尾（Linux 会留下空洞）。
- 改名是一个系统调用（`sys_rename`，本项目增加）：目标已存在时原子地替换它，不支持目录。以上三项的设计与测试见[拓展十三](extensions/13-fs-semantics.md)。
- 根目录是 0 号 inode。设备文件（`/dev/stdin` 等）是 `type = DEVICE` 的 inode，用主设备号区分驱动。
- 修改通过日志写入：一个系统调用的修改是一个操作，多个操作合并成一个事务，提交时先写日志、再写回原位置；断电后启动时重放已提交的事务，每个事务要么完整生效，要么完全不生效（[拓展九](extensions/09-fs-log.md)）。`make run FSLOG=0` 可以换回基础版本的直接写盘。

### 6.3 磁盘映像的内容

`make run` 由宿主机上的 `mkfs` 生成磁盘映像，最终布局见 [8.8 节](extensions/08-gcc.md)：`/bin`（shell 与基本命令）、`/sbin`（系统管理）、`/usr/bin`（gcc、python、vim、网络工具等应用程序）、`/test`（test_1 ~ test_24 与 `crash` 等实验程序，子目录 `gcctest` 与 `pytest` 分别是编译器和 Python 解释器的测试文件）、`/usr/include` `/usr/lib`（头文件与 C 库，子目录 `/usr/lib/python` 是用 Python 写的标准库）、`/usr/share/code`（浏览器编辑器的网页）、`/home`（用户的工作区，shell 从这里启动；示例程序在 `/home/demo`，欢迎页 `Astra.html` 由 `httpd` 提供），`/dev` 由内核启动时创建。

## 7 出错时：panic 与调用栈

`assert` 失败、内核态的非法访问、Rust 的 panic 最终都进入 `lib/panic.c` 的 `panic()`：

1. 第一个 panic 的核用一次原子操作成为 `panic_hart`，设置 `panicked` 并向其他核发 IPI。
2. 其他核在三个地方检查 `panicked`，发现后关掉全部中断、执行 `wfi` 停下：进入 trap 时（IPI 走到这里）、自旋等锁时、向 UART 输出时。系统调用期间中断是关着的，正在执行系统调用的核要等到后两处之一，或者返回用户态后再次陷入，才会停。
3. `panic_hart` 打印原因和调用栈，然后停机。它输出时不再拿 `printf` 的锁：锁可能就在自己手里，或者持有者已经停下。处理过程中再次出错只报告一行 `panic again`。

内核异常（例如访问空指针）先停下其他核，再打印 `sepc`、`stval`，所以这几行不会和别的核的输出混在一起。

调用栈沿栈帧指针 `s0` 走（C 用 `-fno-omit-frame-pointer`、Rust 用 `force-frame-pointers` 编译），只在当前内核栈的范围内向高地址移动，返回地址必须落在内核代码段，所以栈被写坏时最多提前结束。内核只打印地址，`scripts/backtrace.sh <日志>` 用 `addr2line` 换成函数名和行号，`make test` 遇到 panic 时会自动做这一步。下面是让内核写地址 0 的实测输出（`make panictest` 的第 2 种）：

```
unexpected exception: Store/AMO page fault
trap_id = 15, sepc = 0x80205efc, stval = 0x0
  at panic_test at src/kernel/lib/panic.c:132

panic! trap_kernel_handler
backtrace (cpu 0, process 4 panic):
  0x000000008020e43e  trap_kernel_handler at src/kernel/trap/trap_kernel.c:146
  0x0000000080200214  kernel_vector at src/kernel/trap/trap.S:53
  0x000000008020c650  syscall at src/kernel/syscall/syscall.c:128
  0x000000008020e732  trap_user_handler at src/kernel/trap/trap_user.c:95
all cpus halted
```

限制：

- 出错的函数如果还没有建立自己的栈帧，它的调用者会缺一层（上例中缺了 `sys_panictest`），出错位置以 `sepc` 为准。
- 内核栈溢出碰到保护页时，保存现场本身又会缺页，走不到 `panic`。

## 8 测试一览

| 测试 | 覆盖内容 | 文档 |
| --- | --- | --- |
| `TEST=1~7` | lab7/lab8 的内核态与用户态自测（buffer、位图、inode、目录） | [labs.md](labs.md) |
| `test_1` ~ `test_4` | 教师提供的 lab9 测试：文件读写、目录、设备、exec | [labs.md](labs.md) |
| `test_5` | 错误路径与内存边界（54 项） | [design.md](design.md) |
| `test_6` | 写时复制与懒分配 | [拓展一](extensions/01-cow-lazy.md) |
| `test_7` | 管道、`dup2`、`getcwd`、shell 的 `&&` | [拓展二](extensions/02-pipe-shell.md) |
| `test_8` | MLFQ 调度；时间片不能靠睡眠刷新 | [拓展三](extensions/03-mlfq.md) |
| `test_9` | 系统信息、`kill`、`waitpid` | [拓展四](extensions/04-proc-mgmt.md) |
| `test_10` | 18 个畸形 ELF 用例 | [拓展六](extensions/06-rust-elf.md) |
| `test_11` | 信号、进程组；浮点现场；信号与睡眠的竞争 | [拓展七](extensions/07-signal.md) |
| `test_12` ~ `test_14` | 汇编器、C 语言 694 项检查、与 GCC 编译结果对比 | [拓展八](extensions/08-gcc.md) |
| `test_15` | 文件系统日志：合并写入、大写入拆分、并发写入、删除 | [拓展九](extensions/09-fs-log.md) |
| `test_16` | 内核页、用户页耗尽时 fork 失败、进程被终止而内核继续运行；磁盘缓冲区借用户页、交还页面 | [拓展十](extensions/10-oom.md) |
| `test_17` | 作业控制：停止与继续、`waitpid` 报告停止、系统调用重新执行、孤儿进程、`SIGTTIN` | [拓展十一](extensions/11-job-control.md) |
| `test_18` | 线程：创建与回收、退出语义、futex/互斥锁/条件变量、并发缺页、`munmap` 后的 TLB 刷新、并行加速、停止整个进程、多线程进程的 fork/exec | [拓展十二](extensions/12-threads.md) |
| `test_19` | 超过一个块的目录：创建、查找、读目录、槽位复用、间接块、反查路径、非空判断、`ls` | [拓展十三](extensions/13-fs-semantics.md) |
| `test_20` | `O_TRUNC`、`O_APPEND`：清空后仍是同一个文件并归还数据块、并发追加、shell 重定向与 `cp` | [拓展十三](extensions/13-fs-semantics.md) |
| `test_21` | 原子改名：覆盖已有目标、各种失败情形、跨目录、并发读者、反方向改名 | [拓展十三](extensions/13-fs-semantics.md) |
| `test_22` | 网络：回环、参数检查、超时与信号、UDP、TCP 与域名查询、经过网卡向网关发回显请求与下载文件、资源归还 | [拓展十五](extensions/15-network.md) |
| `test_23` | Python 解释器：11 个程序的输出与 CPython 逐字节比较、命令行、Ctrl-C、内存用尽 | [拓展十六](extensions/16-python.md) |
| `test_24` | 伪终端：行编辑、信号只影响自己的终端、挂断、窗口大小、缓冲区写满、资源归还 | [拓展十八](extensions/18-pty-terminal.md) |
| `scripts/crashtest.sh` | 断电实验：每一次写盘之后断电，检查重启后的一致性 | [拓展九](extensions/09-fs-log.md) |
| `scripts/panictest.sh` | 四种内核 panic：打印原因与调用栈，之后所有核停下 | 第 7 节 |
| `scripts/nettest.sh` | 宿主机与 Astra 用 HTTP 互传文件 | [拓展十五](extensions/15-network.md) |
| `scripts/codetest.sh` | 浏览器编辑器 `code` 的服务端与网页终端 | [拓展十七](extensions/17-code.md)、[拓展十八](extensions/18-pty-terminal.md) |
| `scripts/demo.py` | 功能演示：依次输入各场景的命令并检查输出 | [功能演示](demo.md) |
| `scripts/jobctl.sh` | 作业控制的按键测试：Ctrl-Z、`jobs`、`ps`、`bg`、`fg` | [拓展十一](extensions/11-job-control.md) |
