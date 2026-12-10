# 拓展功能说明

本文档说明在基础版本 `base-lab9` 之上做的拓展。每一部分都按“基础版本原来怎么做 → 存在什么问题 → 现在怎么做 → 关键流程 → 代码在哪里 → 怎么测试”的顺序组织，读者可以对照源码阅读。
文中的测试输出和性能数据都来自 QEMU（virt 机器，2 核）上的实际运行；QEMU 的时钟是模拟时钟，耗时类数据只用于相对比较。

## 0 总览

| 拓展 | 主要内容 | 主要文件 | 新增系统调用 | 测试 | 对照开关 |
| --- | --- | --- | --- | --- | --- |
| 1 写时复制与懒分配 | fork 不复制数据页；堆/mmap/栈按需分配；统一缺页处理 | `mem/pmem.c` `mem/uvm.c` `trap/trap_user.c` | 35 `memstat` | `test_6` | `EAGER_FORK=1` |
| 2 管道与 shell | 管道、重定向、控制台原始模式与带超时等待、带行编辑的 shell、常用工具、类 vim 编辑器 | `fs/pipe.c` `lib/console.c` `src/user/*.c` | 36 `pipe` 37 `dup2` 38 `getcwd` 39 `consmode` 42 `cons_wait` | `test_7` 与脚本化按键 | — |
| 3 MLFQ 调度器 | 4 级反馈队列、降级、睡眠保持级别、周期提升、IPI 抢占、`wfi` 空闲 | `proc/sched.c` `proc/proc.c` `trap/*.c` | 40 `schedstat` 41 `nice` | `test_8` | `SCHED=rr` |
| 4 系统信息与进程管理 | `uname` `free` `df` `ps` `kill` `uptime` `sleep` 命令；kill 的标记 + 可中断等待机制；空闲块/inode 计数；shell 后台任务 `&` 与 `jobs` | `proc/proc.c` `fs/bitmap.c` `syscall/sysfunc.c` `user/sh.c` | 43 `uname` 44 `procinfo` 45 `statfs` 46 `kill` 47 `uptime` 48 `waitpid`，扩展 35 `memstat` | `test_9` | — |
| 5 Rust 模块（一）：构建接入 | Rust `no_std` 静态库与 C 链接进同一个内核；双向调用、`kprintln!`、panic 转交 C；`--gc-sections` | `src/kernel/rust/` `Makefile` | — | 启动输出、panic 验证、完整回归 | `RUST=0` |
| 6 Rust 模块（二）：ELF 解析 | exec 的 ELF 校验与解析改用 Rust：边界检查读取、`checked_add`、不截断；C 只做 I/O 与页表；拒绝时打印原因 | `rust/src/elf.rs` `proc/exec.c` | — | `test_10`（18 个畸形 ELF 用例）、`cargo test` | `RUST=0` |
| 7 信号机制与 Ctrl-C | 信号的发送与投递、用户处理函数与 sigreturn、处理期间屏蔽、128+sig 退出码；进程组与控制台前台进程组，Ctrl-C 只中断前台任务 | `proc/signal.c` `lib/console.c` `trap/trap_user.c` `user/sh.c` | 修改 46 `kill`，新增 49 `signal` 50 `sigreturn` 51 `setpgid` 52 `tcsetpgrp` | `test_11`、Ctrl-C 按键脚本 | — |
| 8 C 编译器 gcc | 在 Astra 里编译 C 程序：预处理、语法分析、栈式代码生成、两遍汇编器、ELF 输出，去掉未用到的代码；磁盘上的头文件与 libc；`mkfs` 支持一级间接映射 | `src/user/gcc/` `src/user/sysroot/` `src/mkfs/mkfs.c` | — | `test_12`（汇编器）、`test_13`（450 项语言检查与错误用例）、`test_14`（与 GCC 编译结果对比）、`make gcc-asmcheck` | — |

对照开关是编译选项，切换前需要 `make clean`，例如 `make clean && make run PROG=test_8 SCHED=rr`。

---

## 1 写时复制 fork 与懒分配

### 1.1 基础版本的逻辑

| 操作 | 基础版本的做法 | 代码位置（`base-lab9`） |
| --- | --- | --- |
| `fork` | `uvm_copy_pgtbl` 依次对“代码+数据+堆”、用户栈、每个 mmap 区域调用 `copy_range`；`copy_range` 对每一页 `pmem_alloc` 一个新物理页，`memmove` 复制 4KB，再映射到子进程页表 | `mem/uvm.c` `copy_range` |
| `brk` 增长 | `uvm_heap_grow` 对新增范围的每一页立刻 `pmem_alloc` 并映射 | `mem/uvm.c` `uvm_heap_grow` |
| `mmap` | `uvm_mmap` 登记区域后立刻为每一页分配物理页并映射 | `mem/uvm.c` `uvm_mmap` |
| 缺页异常（scause 13/15） | 只处理一种情况：访问地址在用户栈下方时 `uvm_ustack_grow` 扩栈；其他情况直接杀死进程 | `trap/trap_user.c` |
| 内核访问用户内存（`copyin/copyout`） | `user_va_to_pa` 要求 PTE 已经存在并带有对应权限，否则视为非法地址 | `mem/uvm.c` |
| 释放物理页 | 空闲链表按地址有序；释放时从头遍历找插入位置，顺便检查重复释放，O(空闲页数) | `mem/pmem.c` `pmem_free` |

存在的问题：
- 一个占用 8MB 的进程 `fork` 要复制 2048 页，而 shell 场景里子进程往往马上 `exec`，复制的内容立即被丢弃。
- 申请了很大的堆或 mmap 却只用一小部分时，没用到的部分也占着物理页。
- 用户页的释放需要遍历空闲链表，页数多时很慢。

### 1.2 现在的逻辑（概述）

1. **用户物理页有引用计数**：同一个物理页可以被多个页表映射，引用数减到 0 才真正回收。
2. **fork 只复制页表**：父子进程共享所有数据页。原本可写的页在父子两边都被改成只读并打上 `PTE_COW` 标记。
3. **谁先写谁复制**：任何一方写 COW 页触发缺页异常，内核为它复制一份私有页（如果它已经是唯一使用者，就直接恢复可写，不必复制）。
4. **懒分配**：`brk`、`mmap` 只记录边界，不分配物理页；第一次访问时缺页处理分配一个清零的页。用户栈本来就按需增长，现在也走同一个入口。
5. **统一缺页处理 `uvm_fault`**：用户态缺页、内核代表用户访问内存（系统调用读写用户缓冲区）都调用它。

### 1.3 关键数据结构

| 名称 | 位置 | 说明 |
| --- | --- | --- |
| `PTE_COW` | `mem/type.h`，PTE 第 8 位 | RISC-V PTE 的第 8、9 位（RSW）留给软件使用，这里用第 8 位表示“这是写时复制页”。COW 页的 `PTE_W` 一定是 0。 |
| `page_ref[MAX_USER_PAGES]` | `mem/pmem.c` | 每个用户物理页一个 `uint16` 引用数，下标是页在用户区域内的序号 `(pa - user_region.begin) / PGSIZE`，由用户区域的锁 `user_region.lk` 保护。0 表示空闲。 |
| `stat_cow_faults` / `stat_lazy_faults` | `mem/uvm.c` | 累计的写时复制缺页次数、懒分配缺页次数，由 `sys_memstat` 返回给用户。 |

引用计数的接口：

| 函数 | 作用 |
| --- | --- |
| `pmem_alloc(false)` / `pmem_alloc_reserve(false, n)` | 分配用户页，引用数置 1 |
| `pmem_ref_inc(pa)` | 引用数 +1（fork 共享页面时调用） |
| `pmem_ref_get(pa)` | 读引用数（判断 COW 页是否已经只剩自己在用） |
| `pmem_free(pa, false)` | 引用数 -1；减到 0 才放回空闲链表。用户页改为 O(1) 头插，重复释放由“引用数已经是 0”检测 |

内核页（页表、trapframe、管道等）不共享，仍然使用原来按地址有序的空闲链表。

### 1.4 关键流程

#### (a) fork：`uvm_copy_pgtbl` → `copy_range`

对父进程每一个已经映射的用户页（未分配的懒分配页直接跳过）：

1. 取出物理地址 `pa`。
2. 如果父进程的 PTE 可写：清掉 `PTE_W`、置上 `PTE_COW`。
3. 用同样的权限（含 `PTE_COW`）把 `pa` 映射到子进程页表。
4. `pmem_ref_inc(pa)`。

全部完成后 `sfence.vma` 刷新本核 TLB（父进程的 PTE 被去掉了写权限，TLB 里可能还缓存着可写的旧项）。
代码段本来就是只读的，直接共享，不需要 COW 标记。fork 不再需要为数据页分配内存，因此也不会因为数据页而内存不足。

示例：父进程有一个可写的堆页 P，fork 之后：

| 时刻 | 父进程 PTE | 子进程 PTE | P 的引用数 |
| --- | --- | --- | --- |
| fork 前 | P，可写 | — | 1 |
| fork 后 | P，只读 + COW | P，只读 + COW | 2 |
| 子进程写入后 | P，只读 + COW | P'（新复制），可写 | 1 |
| 父进程再写入 | P，可写（引用数为 1，直接恢复，不复制） | P'，可写 | 1 |

#### (b) 缺页处理：`uvm_fault(p, va, write)`

| 情况 | 处理 | 计数 |
| --- | --- | --- |
| `va` 不在用户空间（`< USER_BASE` 或 `>= TRAPFRAME`） | 返回 -1（非法访问） | — |
| PTE 存在、是 COW 页、访问是写 | `cow_break`：引用数为 1 则直接恢复 `PTE_W`；否则分配新页、复制 4KB、替换 PTE、`pmem_free` 旧页（引用数 -1） | COW |
| PTE 存在，其他情况（例如写只读的代码段） | 返回 -1（非法访问） | — |
| PTE 不存在，地址在用户栈下方（`MMAP_END` 到栈底之间） | `uvm_ustack_grow` 扩栈，可能一次扩多页 | 懒分配 |
| PTE 不存在，地址在堆内（`< heap_top`）或某个 mmap 区域内 | 分配一个清零页并映射为可读写 | 懒分配 |
| 其他 | 返回 -1（非法访问） | — |

分配失败（物理内存耗尽）也返回 -1。调用者据此决定后果：用户态缺页则杀死该进程，系统调用则返回错误，内核本身不会 panic。

#### (c) 调用 `uvm_fault` 的两个入口

| 入口 | 位置 | 说明 |
| --- | --- | --- |
| 用户态缺页 | `trap/trap_user.c`，scause 13（读）/ 15（写） | 成功则返回用户态重新执行出错的那条指令；失败按非法访问处理，打印信息后 `proc_exit(-1)` |
| 内核代表用户访问 | `mem/uvm.c` `user_va_to_pa` | `uvm_copyin/uvm_copyout/uvm_copyin_str` 发现页不存在或权限不够（写 COW 页）时，先调用 `uvm_fault`，成功后重新查 PTE |

第二个入口很重要。例如 `read(fd, buf, n)` 中的 `buf` 可能是刚 `brk` 出来、从没访问过的堆，或者是 fork 后与父进程共享的 COW 页。内核往里写之前必须先分配或复制，否则要么失败，要么写到父子共享的页上，破坏父进程的数据。

#### (d) 懒分配的边界检查

`brk` 和 `mmap` 不再逐页分配，但如果申请的页数已经超过当前全部空闲用户页，一定无法满足，因此直接返回 -1，与基础版本“内存不足时返回错误”的语义保持一致。
`brk` 收缩、`munmap`、进程退出时，未分配的页 PTE 本来就无效，`vm_unmappages` 会跳过；已分配的页通过 `pmem_free` 减引用数。

### 1.5 新旧对比

| 场景 | 基础版本 | 现在 |
| --- | --- | --- |
| fork 一个有 N 个已访问页的进程 | 分配并复制 N 页 | 只复制页表；数据页引用数 +1 |
| fork 后子进程立即 exec | N 页复制后又被释放 | 没有数据页复制 |
| 父子进程写同一页 | 各自已经有私有副本 | 第一次写时复制，之后各自独立 |
| `brk(+100 页)` 后只用 1 页 | 占用 100 页 | 占用 1 页 |
| 释放一个用户页 | O(空闲页数) 有序插入 | O(1) |
| 系统调用写入未访问的堆缓冲区 | 页早已分配，直接写 | 先缺页分配，再写 |

### 1.6 代码位置

| 函数 / 符号 | 文件 | 作用 |
| --- | --- | --- |
| `page_ref`、`pmem_ref_inc`、`pmem_ref_get`、`pmem_free` | `src/kernel/mem/pmem.c` | 用户页引用计数 |
| `copy_range`、`uvm_copy_pgtbl` | `src/kernel/mem/uvm.c` | fork 时共享页面并设置 COW |
| `uvm_fault`、`cow_break`、`in_mmap_region` | `src/kernel/mem/uvm.c` | 统一缺页处理 |
| `user_va_to_pa` | `src/kernel/mem/uvm.c` | 内核代表用户访问内存时调用缺页处理 |
| `uvm_mmap`、`sys_brk` | `src/kernel/mem/uvm.c`、`src/kernel/syscall/sysfunc.c` | 懒分配（只登记边界） |
| `trap_user_handler` 中 case 13/15 | `src/kernel/trap/trap_user.c` | 用户态缺页入口 |
| `sys_memstat` | `src/kernel/syscall/sysfunc.c` | 返回空闲页数与缺页统计 |
| `#ifdef EAGER_FORK` | `src/kernel/mem/uvm.c` | 对照实验：回到立即复制 |

### 1.7 测试：`test_6`

运行：`make run PROG=test_6`。检查项（实际输出全部为 `[ ok ]`，最后是 `all checks passed`）：

| 检查项 | 验证的机制 |
| --- | --- |
| `brk` 增加 100 页不占用物理页、不产生缺页 | 堆懒分配 |
| 逐页访问 100 页，恰好分配 100 页、产生 100 次懒分配缺页 | 按需分配 |
| 懒分配页中未写过的字节为 0 | 新页清零 |
| `mmap` 64 页不占用物理页；访问 1 页只分配 1 页 | mmap 懒分配 |
| `read(/dev/zero)` 直接写入未访问的 mmap 页，读回为 0 | 内核代访问触发缺页 |
| fork 后子进程读取全部数据，不复制任何页 | 读共享 |
| 子进程写 10 页，恰好复制 10 页、产生 10 次 COW 缺页 | 写时复制 |
| 子进程退出后它的私有副本全部归还 | 引用计数回收 |
| 父进程的数据不受子进程写入影响 | 隔离性 |
| 父进程先写，子进程仍看到 fork 时刻的值 | 父进程一方的 COW |
| 子进程通过 `read` 系统调用写 COW 页，父进程数据不变 | 内核代访问 COW 页 |

性能对照：一个已访问 2048 页（8MB）的进程执行一次 `fork`（两次运行）：

| 方式 | fork 耗时 | fork 消耗的用户页 |
| --- | --- | --- |
| 写时复制（默认） | 968 us / 901 us | 1 |
| 立即复制（`EAGER_FORK=1`） | 5052 us / 4236 us | 2056 |

### 1.8 限制

- `exec` 加载 ELF 仍然一次性读入全部段（没有做按需从文件载入）。
- 没有换页（swap），物理内存耗尽时缺页处理失败，进程被终止。
- 进程同一时刻只在一个核上运行，切换到用户态时会执行 `sfence.vma`，因此修改 PTE 后只需要刷新本核 TLB，不需要跨核 TLB 击落。

---

## 2 管道、重定向与用户态 shell

### 2.1 基础版本的逻辑

- 没有管道，也没有把文件描述符复制到指定编号的方法，无法实现重定向。
- 控制台只有“行模式”：内核 `cons_edit` 负责回显和退格，用户 `read` 要等到回车才返回整行。程序拿不到方向键、Tab 这些按键。
- 没有 shell：`initcode` 用 fork + exec 启动一个固定的测试程序（`PROG` 指定），等它结束就停下。

### 2.2 新增系统调用

| 编号 | 用户态函数 | 说明 | 返回值 |
| --- | --- | --- | --- |
| 35 | `sys_memstat(memstat_t *st)` | 空闲内核页/用户页数、累计 COW 缺页数、懒分配缺页数 | 0 / -1 |
| 36 | `sys_pipe(uint32 fds[2])` | 创建管道，`fds[0]` 读端，`fds[1]` 写端 | 0 / -1 |
| 37 | `sys_dup2(old, new)` | 让 `new` 指向 `old` 的文件；`new` 原来打开则先关闭；`old == new` 时什么也不做 | `new` / -1 |
| 38 | `sys_getcwd(buf, len)` | 写入工作目录绝对路径 | 路径长度 / -1（缓冲区太小或地址非法） |
| 39 | `sys_consmode(raw)` | 1：控制台原始模式；0：行模式 | 0 |
| 42 | `sys_cons_wait(ticks)` | 等到控制台有可读字节或经过 `ticks` 个时钟滴答为止（0 表示只查询） | 可读字节数，超时为 0 |

此外：控制台在行模式下把 Ctrl-D 当作文件结束符（空行按 Ctrl-D 使 `read` 返回 0）；内核允许用户态读 `time` 寄存器（`scounteren`），用户库提供 `rdtime()` 用于计时。

### 2.3 管道（`src/kernel/fs/pipe.c`）

**数据结构**：一个管道占一个内核页：

| 字段 | 说明 |
| --- | --- |
| `lk` | 自旋锁，保护下面所有字段 |
| `data[4000]` | 环形缓冲区 |
| `nread` / `nwrite` | 已读走 / 已写入的字节总数（只增不减，取模得到位置；`nwrite - nread` 就是缓冲区里的数据量） |
| `read_open` / `write_open` | 读端 / 写端是否还开着 |

**和文件层的集成**：`file_t` 新增 `type` 字段（`FILE_TYPE_INODE` 或 `FILE_TYPE_PIPE`）和 `pipe` 指针。管道的两端是两个 `file_t`，所以 `read/write/close`、`dup/dup2`、fork 继承、exit 自动关闭全部复用原有文件层代码。`file_read/file_write` 看到 `FILE_TYPE_PIPE` 就转给 `pipe_read/pipe_write`；`file_close` 在最后一个引用消失时调用 `pipe_close`。

**读写语义**：

| 情况 | 行为 |
| --- | --- |
| 读：缓冲区有数据 | 读走可用的数据（最多 `len` 字节），立即返回 |
| 读：缓冲区空，写端还开着 | 睡眠在 `&nread` 上，直到有数据或写端关闭 |
| 读：缓冲区空，写端已全部关闭 | 返回 0（EOF） |
| 写：缓冲区有空间 | 写入，缓冲区满了就唤醒读者并睡眠在 `&nwrite` 上，直到全部写完 |
| 写：读端已全部关闭 | 停止写入，返回已写入的字节数（避免永远阻塞） |
| 一端关闭 | 唤醒另一端的等待者；两端都关闭后释放管道页 |
| `lseek` / `fstat` / `get_dentries` | 返回错误 |

拷贝方式：内核先在栈上的 64 字节临时数组和用户内存之间 `copyin/copyout`，再搬进或搬出环形缓冲区，以避免持有管道自旋锁时访问用户内存出错（用户地址非法时只返回已经完成的部分）。

### 2.4 控制台原始模式（`src/kernel/lib/console.c`）

内核只增加了一个开关，所有编辑功能都放在用户程序里。

| | 行模式（默认，基础版本的行为） | 原始模式（`consmode(1)`） |
| --- | --- | --- |
| 回显 | 内核回显每个字符 | 不回显，由程序自己输出 |
| 退格、Ctrl-U | 内核在当前行里删除 | 作为普通字节交给程序 |
| `read` 何时返回 | 读到换行（或 Ctrl-D、缓冲区满） | 读到至少 1 个字节、缓冲区暂时空了就返回 |
| Ctrl-D | 文件结束符 | 普通字节 4 |
| 回车 `\r` | 转换成 `\n` | 同样转换成 `\n` |

**带超时等待 `cons_wait`**：方向键在终端里是 `ESC [ A` 这样的多字节序列，和单独按下的 Esc 开头相同。程序读到 `ESC` 时必须“再等一小会儿”才能判断：后续字节紧接着到来就是转义序列，否则是单独的 Esc（vim 的 `ttimeoutlen`、ncurses 的 `ESCDELAY` 也是这个思路，Linux 上通过 `select/poll` 的超时或 termios 的 `VTIME` 实现）。
原来的 `read` 只会一直阻塞，没有超时，因此新增 `cons_wait(ticks)`：

```
cons_wait(ticks):
    持有 cons.lk
    deadline = 当前滴答 + ticks
    while 输入缓冲区为空 且 当前滴答 < deadline:
        timed_waiters++ ; 睡眠在 &cons.read_idx 上 ; timed_waiters--
    返回可读字节数
```

两种事件会唤醒它：有输入时 `cons_edit` 唤醒 `&cons.read_idx`；每个时钟滴答 `timer_update` 调用 `cons_timer_tick`，如果有带超时的等待者就唤醒它们，让它们检查是否已经超时。
`cons_timer_tick` 在放开时钟锁之后、持有 `cons.lk` 时唤醒，和 `cons_wait` 里“检查超时 → 睡眠”互斥，不会丢失唤醒；加锁顺序固定为 `cons.lk` → 时钟锁。
超时以时钟滴答（0.1 秒）为单位；终端发送转义序列的几个字节几乎同时到达，等 1 个滴答足够区分。

安全措施：记录是哪个进程打开了原始模式，它退出时（包括被杀死）`proc_exit` 调用 `cons_proc_exit` 自动恢复行模式，终端不会卡在原始模式。切换模式不丢弃已经敲下但还没被读走的字符。

### 2.5 shell（`src/user/sh.c`）

`make run` 默认启动 `sh`。整体结构：

```
main 循环:
    getcwd → 拼出提示符 "路径 $ "
    read_line()   原始模式下逐字节读取, 行编辑器处理按键, 回车后恢复行模式
    parse()       把一行拆成最多 8 个阶段 (以 | 分隔), 每个阶段有 argv 和 < > >> 重定向
    run_line()    内置命令直接执行; 否则为每个阶段 fork, 子进程里 dup2 接好管道和重定向后 exec
                  父进程关闭不再需要的管道端, 最后用 waitpid 逐个等待本行启动的子进程
                  (行尾有 & 时不等待, 登记为后台任务, 见 4.6)
    每次显示提示符之前: 不阻塞地回收已经结束的后台任务并报告
```

执行一个管道 `a | b | c` 的过程：对第 i 个阶段，如果后面还有阶段就先 `pipe()`；`fork` 出子进程，子进程把上一阶段管道的读端 `dup2` 到标准输入，把本阶段管道的写端 `dup2` 到标准输出，再处理 `<`、`>`、`>>`，最后 `exec`。父进程必须及时关闭自己手里的写端，否则下游读者永远等不到 EOF。

命令查找：命令名含 `/` 时按路径执行；否则依次尝试 `/bin/命令`、`/test/命令`（相当于 `PATH=/bin:/test`，`exec` 成功就不会返回），都失败时输出 `command not found`。因此测试程序既可以写 `test_7`，也可以写 `/test/test_7`。

**语法**

| 语法 | 含义 | 示例 |
| --- | --- | --- |
| `cmd arg...` | 运行程序（参数以空格分隔，最多 16 个，不支持引号） | `echo hello world` |
| `a \| b` | 管道，最多 8 个阶段 | `ls \| grep test \| wc` |
| `< file` | 标准输入来自文件 | `wc < a.txt` |
| `> file` | 标准输出写入文件（覆盖） | `ls > list.txt` |
| `>> file` | 标准输出追加到文件末尾 | `echo hi >> log.txt` |
| `cmd &` | 后台运行，不等待它结束（`&` 只能在行尾，可以用于整条管道） | `sleep 100 &` |

**内置命令**（只在单独一条命令时生效）

| 命令 | 说明 |
| --- | --- |
| `cd 目录` | 改变 shell 的工作目录 |
| `pwd` | 输出工作目录 |
| `exit` | 退出 shell |
| `jobs` | 列出还在运行的后台任务 |

**行编辑按键**

| 按键 | 作用 |
| --- | --- |
| ← / → | 光标左右移动 |
| Home / Ctrl-A | 到行首 |
| End / Ctrl-E | 到行尾 |
| Backspace | 删除光标前的字符 |
| Delete | 删除光标处的字符 |
| Ctrl-U | 删除光标前的所有内容 |
| Ctrl-K | 删除光标后的所有内容 |
| ↑ / ↓ | 浏览历史命令（最近 32 条，去掉空行和连续重复；浏览时保留正在输入的内容，↓ 到底会恢复它） |
| Tab | 补全（见下） |
| Esc（单独按下） | 忽略（等待 1 个滴答没有后续字节，就确认是单独的 Esc） |
| Ctrl-C | 放弃当前行 |
| Ctrl-D | 空行时退出 shell；否则删除光标处字符 |
| Enter | 执行 |

Tab 补全规则：光标所在单词前面没有其他单词或者紧跟在 `|` 后面时，视为命令名，在 `/bin` 和 `/test` 中查找（重名只列一次，唯一候选补全后加空格）；否则视为文件名，在当前目录查找，单词里有 `/` 时在对应目录查找。只有一个候选时补全，目录后加 `/`，文件后加空格；多个候选时补全公共前缀；无法继续补全时列出全部候选。

实现方式：每次按键后整行重绘，即 `\r` + 提示符 + 内容 + `ESC[K`（清到行尾）+ `ESC[nD`（光标左移到编辑位置）。行编辑期间控制台处于原始模式，回车后恢复行模式再运行命令，所以 `cat`、`wc` 等程序读标准输入的方式和以前一样。

### 2.6 用户工具

所有 `src/user/*.c` 会被自动编译并写入磁盘：`test_*` 放在 `/test`，其余程序放在 `/bin`（见 2.9）。

| 命令 | 用法 | 说明 |
| --- | --- | --- |
| `ls` | `ls [目录或文件]` | 列出名字、类型（file/dir/dev）、大小、inode 号，按最长的名字对齐各列、大小右对齐；只写设备（如 `/dev/stdout`）以写方式打开取信息 |
| `cat` | `cat [文件...]` | 输出文件内容；无参数时读标准输入 |
| `echo` | `echo 参数...` | 输出参数 |
| `grep` | `grep 子串 [文件...]` | 输出包含子串的行；无文件时读标准输入 |
| `wc` | `wc [文件...]` | 行数、单词数、字节数；无文件时读标准输入 |
| `head` | `head [-n N] [文件...]`、`head -N` | 输出前 N 行（默认 10 行）；无文件时读标准输入，可用在管道里；多个文件时每个前面输出 `==> 文件名 <==`；读够 N 行就停止 |
| `touch` | `touch 文件...` | 文件不存在时创建空文件；已存在则不改动（inode 没有时间戳，无需更新） |
| `uname` `free` `df` `ps` `kill` `uptime` `sleep` | 见第 4 节 | 系统信息与进程管理命令 |
| `mkdir` | `mkdir 目录...` | 创建目录 |
| `rm` | `rm 路径...` | 删除文件或空目录 |
| `cp` | `cp 源 目标`、`cp 源... 目录` | 复制普通文件；目标存在则覆盖（先删除再创建，文件系统没有截断功能）；目标是目录时保留文件名；不支持复制目录 |
| `mv` | `mv 源 目标`、`mv 源... 目录` | 先 `link` 新名字再 `unlink` 旧名字，数据不移动；目标是已有普通文件时先删除；文件系统不允许对目录建硬链接，所以不能移动目录 |
| `clear` | `clear` | 输出 `ESC[2J ESC[H` 清屏 |
| `vim` | `vim 文件` | 类 vim 文本编辑器（见 2.7） |
| `sh` | `sh` | shell，可以嵌套运行，也可以 `sh < 脚本` 批量执行 |

用户库 `help.c` 也做了相应改动：新增 `strcmp/strcpy/strchr/atoi/rdtime`；`fprintf` 改为先写入缓冲区、每次调用只 `write` 一次（否则一条消息会拆成很多次 `write`，写到 `/dev/stderr` 时每次都会带上 `ERROR: ` 前缀）。

### 2.7 文本编辑器 `vim`（`src/user/vim.c`）

**模式切换**

```
            i a I A o O                :
  普通模式 ─────────────→ 插入模式    普通模式 ───→ 命令行
     ↑                       │            ↑            │
     └──────── Esc ──────────┘            └─ Esc/回车 ─┘
```

**普通模式**

| 按键 | 作用 |
| --- | --- |
| `h` / ← / Backspace | 左移 |
| `l` / → / 空格 | 右移 |
| `j` / ↓ | 下移 |
| `k` / ↑ | 上移 |
| `0` / Home | 行首 |
| `$` / End | 行尾 |
| `gg` | 第一行 |
| `G` | 最后一行 |
| `x` / Delete | 删除光标处字符 |
| `dd` | 剪切当前行（放入剪贴板） |
| `yy` | 复制当前行 |
| `p` / `P` | 把剪贴板中的行粘贴到下方 / 上方 |
| `i` / `a` | 在光标前 / 后插入 |
| `I` / `A` | 在行首 / 行尾插入 |
| `o` / `O` | 在下方 / 上方新开一行并插入 |
| `:` | 进入命令行 |

**插入模式**

| 按键 | 作用 |
| --- | --- |
| 可见字符、Tab | 插入 |
| ← → ↑ ↓、Home、End | 移动光标，仍然留在插入模式 |
| Delete | 删除光标处字符 |
| Enter | 在光标处拆成两行 |
| Backspace | 删除前一个字符；在行首时与上一行合并 |
| Esc | 回到普通模式（光标左移一格，和 vim 一致） |

**命令行**

| 命令 | 作用 |
| --- | --- |
| `:w` | 保存 |
| `:w 文件名` | 另存为（之后的 `:w` 也保存到新文件） |
| `:q` | 退出；有未保存的修改时拒绝，提示 `No write since last change (add ! to override)` |
| `:q!` | 放弃修改并退出 |
| `:wq` / `:x` | 保存并退出 |
| `:行号` | 跳到指定行 |
| Esc，或空命令行时按 Backspace | 取消 |

**实现要点**
- **屏幕**：假设终端是 80×24，前 23 行显示文本（文件末尾之后显示 `~`），最后一行是状态栏，显示模式、文件名、`[+]` 修改标记、行号/总行数、列号，或者提示信息、命令行。每次按键后在内存里拼好整屏，再一次 `write` 输出。光标超出屏幕时上下、左右滚动。
- **备用屏幕**：启动时输出 `ESC[?1049h` 切换到终端的备用屏幕，退出时 `ESC[?1049l` 切回，shell 原来的画面会恢复。
- **Esc 与方向键**：方向键实际是 `ESC [ A` 三个字节。所有按键都经过 `getkey()`：读到 `ESC` 后调用 `sys_cons_wait(1)` 最多等 1 个滴答，后续字节到来就继续解析成 `KEY_UP` 等键码，超时则返回单独的 Esc；读多的字节（例如 Alt+键 的第二个字节）放回 `unget` 留给下一次。因此插入模式里方向键只移动光标，单独按 Esc 最多约 0.1 秒后回到普通模式。
- **文本存储**：固定大小的二维数组（2000 行 × 255 字符）放在 bss 段。由于懒分配（拓展 1），只有实际写过的行所在的页才占用物理内存。
- **读写文件**：载入时按 `\n` 拆行，超长行拆成多行并给出提示；保存时先删除原文件再创建，逐行写入并加 `\n`。
- **限制**：不支持撤销、搜索、多文件；制表符显示为一个空格；不能获取真实的终端大小。

### 2.8 测试

- **`test_7`**（`make run PROG=test_7`）：父子进程通过管道传数据、写端关闭后读到 EOF；100000 字节穿过 4000 字节缓冲区且内容校验正确（验证读写双方的阻塞与唤醒）；读端关闭后写入不阻塞；`dup2` 把子进程标准输出重定向到管道；管道上的 `fstat` 被拒绝；越界或未打开的 `dup2` 失败；`getcwd` 正确、缓冲区太小时失败。实际输出全部 `[ ok ]`。
- **shell**：在 QEMU 中实际执行 `echo hello world`、`mkdir d`、`cd d`、`pwd`（输出 `/d`）、`echo abc > f`、`echo def >> f`、`cat f`（输出 abc、def 两行）、`cat f | wc`（输出 `2 2 8`）、`cat < f | grep de`（输出 def）、`ls | grep test_ | wc`。
- **行编辑**：向 QEMU 输入脚本化按键，实际观察到 `ech`+Tab 补全为 `echo `；↑ 调出上一条命令并执行；`echo abXd` 后按两次 ← 插入 `c` 得到 `abcXd`；`/dev/`+Tab 列出 `stdin stdout stderr zero null gpt0`。
- **插入模式方向键**：脚本化按键 `i abc ← ← X → def 回车 line2 ↑ up`，然后 Esc、`G o last` Esc、`:wq`，文件内容为 `aXbdeupf` / `line2c` / `last`，与逐步推算的光标位置一致，说明方向键没有退出插入模式；shell 中 `echo ab` 后单独按 Esc 被忽略，再按 ← 插入 `Z`，执行输出 `aZb`。
- **工具与编辑器**：`vim`（当时名为 `vi`）新建文件并插入两行后 `:wq`，`cat` 内容正确；`gg dd p` 交换两行；修改后 `:q` 被拒绝、`:q!` 后文件不变；方向键移动后插入并保存，内容正确；`cp a.txt b.txt`、`cp a.txt b.txt d`、`mv b.txt c.txt`、`mv c.txt d` 之后 `ls d` 列出三个文件，`cat d/c.txt | wc` 输出 `2 4 27`；`mv d d2`、`cp d x` 给出错误提示；`ls dev` 列出全部 6 个设备。
- **`touch` 与 `head`**：`touch new.txt` 创建大小为 0 的文件；对已有的 `k.txt` 执行 `touch` 后内容仍为 `keep`；`touch /nodir/x` 报错。`ls /bin | head -n 3`、`ls /bin | head -2` 分别输出前 3、2 行；`head list` 输出 10 行；`head -n 1 list k.txt` 输出两个带 `==> 文件名 <==` 标题的段落；`head -n 0` 无输出；`head /bin` 与 `head -n x` 给出错误提示。

### 2.9 磁盘布局：`/bin` 与 `/test`

基础版本的 `mkfs` 只能把文件放进根目录（`mkfs disk.img 文件...`），所有用户程序和测试程序混在一起，并且最多 30 个文件（数组按 `ELF_MAXARGS` 分配）。
现在 `mkfs`（`src/mkfs/mkfs.c`）支持一级子目录：

```
mkfs disk.img [文件 ...] [-d 目录 文件 ...] ...
例: mkfs disk.img -d bin sh.elf ls.elf ... -d test test_1.elf ...   →  /bin/sh  /bin/ls  /test/test_1
```

实现：先解析参数，得到要创建的节点表（根目录、子目录、文件，记录父目录和来源文件）；依次分配 inode（根目录一定是第一个，编号 0）；为每个目录写 `.`、`..` 和孩子的目录项（子目录的 `..` 指向根目录，每个目录不超过一个块即 64 项，与内核的假设一致）；再写入文件内容。
目录的链接数沿用内核 `mkdir` 的约定（父目录中的目录项 + 自己的 `.` = 2）。同一目录下重名会报错；文件总数上限提高到 127（第 8 章为放入头文件、C 库与示例，进一步提高到 255）。
不带参数时仍生成 lab7/lab8 测试用的布局（根目录下的 `ABCD.txt`、`abcd.txt`），`make run TEST=4` 的输出与修改前逐行相同。

`Makefile` 中 `make run` 生成的布局：

```
/
├── bin/    cat clear cp df echo free grep head kill ls mkdir mv ps rm sh sleep touch uname uptime vim wc
├── test/   test_1 ~ test_9
└── dev/    stdin stdout stderr zero null gpt0   (内核启动时创建)
```

（这是本章完成时的布局；之后各章加入了新的工具和测试，第 8 章又加入 `/include` `/lib` `/demo` `/cctest`，最终的布局见 8.8。）

`initcode` 启动的程序也随之改变：`PROG` 以 `test_` 开头时启动 `/test/$(PROG)`，否则启动 `/bin/$(PROG)`（`Makefile` 计算出 `INIT_DIR` 传给 `initcode.c`）。默认 `make run` 启动 `/bin/sh`。
验证：`ls /` 只显示 `bin`、`test`、`dev`；`ls /bin` 列出当时的 12 个工具（之后又加入 `head`、`touch`）；`ls /test | wc` 输出 8 行；shell 中直接输入 `test_7 | grep passed` 输出 `all checks passed`；`/bin/echo full path` 正常执行；`vi`+Tab 补全为 `vim `；`make run PROG=test_1` ~ `test_8` 启动 `/test/test_N` 并全部通过。

### 2.10 限制

- 没有信号机制：Ctrl-C 只在 shell 编辑命令行时有效，不能中断正在运行的程序。（已在第 7 章实现：Ctrl-C 中断前台任务）
- 命令历史只保存在内存里，shell 退出后丢失。
- 不支持引号、变量、通配符、后台运行（`&`）、`;` 和 `&&`。（后台运行 `&` 已在第 4 章实现）

---

## 3 多级反馈队列（MLFQ）调度器

### 3.1 基础版本的逻辑

基础版本的调度器在 `proc.c` 的 `proc_scheduler`，每个核运行一个：

```c
while (1) {
    intr_on();
    for (i = 0; i < N_PROC; i++) {        // 从 0 号槽位扫到 31 号
        lock(proc_list[i]);
        if (state == RUNNABLE) {
            state = RUNNING;
            swtch(调度器上下文 -> 进程上下文);   // 进程让出 CPU 后回到这里
        }
        unlock(proc_list[i]);
    }
}
```

时钟中断每 0.1 秒（`INTERVAL` = 10^6 个时钟周期，1 个“滴答”）一次，中断处理里无条件调用 `proc_yield()`，进程回到 `RUNNABLE`，调度器从下一个槽位继续扫描。
`proc_wakeup` 同样扫描全部 32 个槽位，把等待同一资源的进程改为 `RUNNABLE`。

也就是说，这是一个按槽位顺序轮转、时间片固定 0.1 秒、所有进程平等的调度器。存在的问题：

| 问题 | 说明 |
| --- | --- |
| 没有优先级 | shell 等待键盘被唤醒后，要排在占满 CPU 的进程后面，交互响应慢 |
| 唤醒不抢占 | 被唤醒的进程最快也要等当前进程用完时间片 |
| 顺序由槽位决定 | 新进程排在哪里取决于它拿到哪个空槽位，与到达先后无关 |
| O(N) 扫描 | 每次调度都要给 32 个进程逐个加锁检查 |
| 空转 | 没有可运行进程时调度器循环不停地加锁、解锁、扫描，两个核还在争同一批锁 |
| 无统计 | 看不到每个进程用了多少 CPU |

### 3.2 现在的逻辑：MLFQ 规则

| 规则 | 内容 | 目的 |
| --- | --- | --- |
| 1 | 有 4 级就绪队列（0 级最高）。总是运行最高非空队列的队头 | 优先级 |
| 2 | 同一级内先来先服务、轮流运行 | 同级公平 |
| 3 | 新进程从自己的基础级别开始（默认 0 级） | 新进程先获得较快响应 |
| 4 | 在某一级用完该级的时间片就降一级（最低到 3 级）。时间片：0 级 1 滴答、1 级 2 滴答、2 级 4 滴答、3 级 8 滴答 | 计算型进程逐渐沉到低级，并获得更长的时间片以减少切换 |
| 5 | 主动睡眠（等待 I/O、键盘、管道、`sleep`、`wait`）不改变级别；被唤醒后放在本级队列的**队头**，并重新获得一个完整时间片 | 交互型进程一直留在高级队列 |
| 6 | 每 50 个滴答（约 5 秒）把所有进程提回基础级别 | 防止低级队列的进程饿死；进程行为变化后能重新获得高优先级 |
| 7 | 有更高级别的进程就绪时，当前进程被抢占（不必等时间片用完） | 交互响应 |

一个连续占用 CPU 的进程的级别变化：0 级运行 1 滴答 → 1 级运行 2 滴答 → 2 级运行 4 滴答 → 3 级。累计 7 个滴答（约 0.7 秒）后到达最低级，此后每次运行 8 滴答，直到下一次提升。

### 3.3 数据结构

`proc_t` 中新增的调度字段（都由 `sched_lk` 保护）：

| 字段 | 说明 |
| --- | --- |
| `qnext` | 就绪队列中的下一个进程（单链表） |
| `prio` | 当前级别 |
| `base_prio` | 基础级别（由 `nice` 设置，提升时回到这里，fork 继承） |
| `slice_left` | 当前级别剩余的时间片（滴答数） |
| `cpu_ticks` | 累计占用 CPU 的滴答数 |
| `nsched` | 被调度运行的次数 |

`sched.c` 中的全局状态：

| 名称 | 说明 |
| --- | --- |
| `qhead[4]` / `qtail[4]` | 每一级就绪队列的头和尾 |
| `cpu_level[NCPU]` | 每个核上正在运行的进程的级别；空闲时为 4（`IDLE_LEVEL`），任何进程都比它优先 |
| `slice_ticks[4] = {1, 2, 4, 8}` | 各级时间片 |
| `BOOST_TICKS = 50` | 提升周期 |
| `sched_lk` | 保护以上全部内容 |

### 3.4 进程何时进入就绪队列

所有把进程改为 `RUNNABLE` 的地方都调用 `sched_make_runnable(p, reason)`：

| 事件 | 调用位置 | reason | 级别与时间片 | 排在 | 是否发 IPI |
| --- | --- | --- | --- | --- | --- |
| 创建第一个进程 | `proc_make_first` | `SCHED_NEW` | 基础级别，新时间片 | 队尾 | 是 |
| fork 出子进程 | `proc_fork` | `SCHED_NEW` | 基础级别（继承父进程），新时间片 | 队尾 | 是 |
| 被唤醒 | `proc_wakeup`、`proc_try_wakeup` | `SCHED_WAKEUP` | 级别不变，新时间片 | **队头** | 是 |
| 时间片用完或被抢占 | `proc_yield` | `SCHED_YIELD` | 由 `sched_tick` 决定（见 3.5） | 队尾 | 否 |

调度器取进程：`sched_pick` 从 0 级开始找第一个非空队列，取出队头，`nsched++`，记录 `cpu_level[本核]`。

### 3.5 关键流程

#### (a) 时钟滴答：`sched_tick(p)`

每个核的时钟中断中（用户态 `trap_user.c` 和内核态 `trap_kernel.c` 都有），对正在运行的进程 `p`：

```
p->cpu_ticks++
p->slice_left--
if 时间片用完:
    p->prio = min(p->prio + 1, 3)        # 降级
    p->slice_left = slice_ticks[p->prio]
    让出 CPU (排到新级别的队尾)
else if 存在比 p->prio 更高级别的就绪进程:
    让出 CPU (级别、剩余时间片不变, 排到本级队尾)
else:
    继续运行
启动核额外计数, 每 50 次执行一次 boost()
```

`boost()`：先按 0→3 级的顺序把所有排队的进程依次取出，把全部进程的 `prio` 设为 `base_prio` 并重置时间片，再按原来的顺序重新入队。

#### (b) 唤醒抢占：IPI

只靠时钟检查抢占的话，高优先级进程最多要等 0.1 秒。因此 `sched_make_runnable`（新建或唤醒时）还会在其他核中找出 `cpu_level` 比新进程级别更低（数值更大）的核，优先选空闲核，然后通过 SBI 的 IPI 扩展（`sbi_send_ipi`，扩展号 `0x735049`）向它发送处理器间中断。

对方核收到 S 模式软件中断（scause 中断号 1）后，清除 `sip.SSIP`，调用 `sched_should_preempt(p)`：如果存在更高级别的就绪进程，就 `proc_yield()`。
外设中断（scause 中断号 9，例如键盘输入唤醒了 shell）处理完之后也做同样的检查，因此本核被唤醒的进程也能立即运行。
为了接收 IPI，`timer_init` 在 `sie` 中打开了 `SSIE`。

#### (c) 调度循环与空闲

```c
while (1) {
    intr_off();                 // 关中断: 防止“发现队列为空”和“wfi”之间的中断被错过
    p = sched_pick();
    if (p == NULL) {
        wfi;                    // 睡眠直到有中断 (时钟 / IPI / 外设); 中断挂起时即使关着中断 wfi 也会返回
        intr_on();              // 打开中断, 处理刚才的中断, 然后重新取进程
        continue;
    }
    intr_on();
    lock(p);  p->state = RUNNING;  swtch(...);  unlock(p);
    sched_cpu_idle();           // 进程让出 CPU, 本核暂时标记为空闲
}
```

### 3.6 并发与加锁顺序

- 队列、`cpu_level[]` 和进程里的调度字段都由 `sched_lk` 保护。
- 加锁顺序固定为“进程锁 → `sched_lk`”：`sched_make_runnable` 是在持有进程锁时调用的。
- 因此调度器不能在持有 `sched_lk` 时再去拿进程锁，否则会和上面的顺序相反而死锁。`sched_pick` 取出队头后先释放 `sched_lk`，调度器再获取进程锁。
- 这样做是安全的：进程被取出队列后，状态一直是 `RUNNABLE`，不在任何队列里，只有取出它的那个调度器会把它改成 `RUNNING`，其他代码（唤醒只处理 `SLEEPING` 的进程）不会动它。
- IPI 在释放 `sched_lk` 之后才发送。

### 3.7 新增系统调用

| 编号 | 用户态函数 | 说明 |
| --- | --- | --- |
| 40 | `sys_schedstat(pid, schedstat_t *st)` | 读取进程的 pid、状态、当前级别、基础级别、累计 CPU 滴答、调度次数；`pid = 0` 表示自己；进程不存在返回 -1 |
| 41 | `sys_nice(level)` | 把自己的基础级别设为 `level`（0~3），立即生效；之后 fork 的子进程继承；越界返回 -1 |

### 3.8 代码位置

| 函数 / 符号 | 文件 | 作用 |
| --- | --- | --- |
| `sched_make_runnable`、`sched_pick`、`sched_tick`、`sched_should_preempt`、`boost` | `src/kernel/proc/sched.c` | MLFQ 策略 |
| `proc_scheduler` | `src/kernel/proc/proc.c` | 调度循环（`#ifdef SCHED_RR` 时是基础版本的循环） |
| `proc_fork`、`proc_yield`、`proc_wakeup`、`proc_try_wakeup` | `src/kernel/proc/proc.c` | 入队位置 |
| `proc_schedstat` | `src/kernel/proc/proc.c` | 读取统计信息 |
| case 1 / 5 / 9 | `src/kernel/trap/trap_user.c`、`trap_kernel.c` | IPI、时钟、外设中断后的调度检查 |
| `sbi_send_ipi` | `src/kernel/arch/sbi.c` | 发送处理器间中断 |
| `NLEVEL`、`SCHED_NEW/WAKEUP/YIELD`、`schedstat_t` | `src/kernel/proc/type.h` | 常量与结构 |

### 3.9 测试：`test_8`

运行：`make run PROG=test_8`；对照：`make clean && make run PROG=test_8 SCHED=rr`。

功能检查（MLFQ 下实际输出全部 `[ ok ]`）：

| 检查项 | 实际结果 |
| --- | --- |
| `nice(4)` 越界被拒绝；`schedstat` 查不存在的 pid 失败 | ok |
| 新进程从 0 级开始 | ok |
| `nice(2)` 后立即处于 2 级，子进程继承基础级别 2 | ok |
| 连续占用 CPU 0.9 秒的进程降到 3 级 | 输出 `level 3, 9 ticks of CPU, scheduled 4 times`（调度 4 次，与 0→1→2→3 逐级降级一致） |
| 每次只运行一点就睡眠的进程停留在 0 级 | 输出 `level 0` |

对照实验：4 个各占满 CPU 5 秒的进程，与 1 个反复执行 `sleep(1)` 的交互进程同时运行（2 个核），记录交互进程 20 次 `sleep(1)` 的实际耗时（两次运行）：

| 调度器 | `sleep(1)` 平均耗时 | 最长耗时 | 4 个计算进程的 CPU 滴答（合计） |
| --- | --- | --- | --- |
| 基础轮转（`SCHED=rr`） | 195 ms / 180 ms | 301 ms / 300 ms | 23 28 27 23 (101) / 24 23 26 27 (100) |
| MLFQ | 100 ms / 100 ms | 100 ms / 100 ms | 23 25 26 26 (100) / 22 26 27 25 (100) |

解读：
- `sleep(1)` 本身就要等 1 个滴答（100 ms）。MLFQ 下交互进程醒来后立刻得到 CPU，没有额外等待。
- 基础轮转下，醒来的进程要排在计算进程后面，平均多等约 0.1 秒，最长多等 0.2 秒。
- 两种调度器下 CPU 总量相同（2 个核 × 5 秒 = 100 滴答），4 个计算进程分到的 CPU 也大致均等，MLFQ 没有损失吞吐和公平性。
- 轮转基线不统计调度次数（`nsched` 恒为 0）。

回归：`test_1` ~ `test_7`、`TEST=1/4/6/7` 在 MLFQ 下运行正常。

### 3.10 限制

- 时间片以 0.1 秒的时钟滴答为单位，粒度较粗。
- 所有核共享一组全局队列和一把锁；2 个核时没有问题，核数多了以后可以改为每核一组队列并做负载均衡。
- IPI 目标的选择只看各核当前进程的级别，不考虑缓存亲和性。
- `nice` 只能设置 4 个级别，没有按比例分配 CPU 的机制（如 CFS 的权重）。

---

## 4 系统信息与进程管理命令

### 4.1 背景：Linux 怎么提供这些信息

| 命令 | Linux 的做法 | Astra 的做法 |
| --- | --- | --- |
| `uname` | 系统调用 `uname(struct utsname *)` | 新增系统调用 `uname`（43） |
| `free` | 读 `/proc/meminfo`（内核在读时现场生成文本） | 扩展已有的 `memstat`（35），增加总页数 |
| `df` | 系统调用 `statfs` / `statvfs` | 新增系统调用 `statfs`（45） |
| `ps` | 遍历 `/proc/[pid]/stat` | 新增系统调用 `procinfo`（44），按进程表槽位读取 |
| `kill` | 系统调用 `kill(pid, sig)`，发送信号 | 新增系统调用 `kill`（46），只有“终止”这一种效果 |
| `uptime` | 读 `/proc/uptime`，或系统调用 `sysinfo` | 新增系统调用 `uptime`（47），返回时钟滴答数 |

Astra 没有 `/proc` 文件系统。现有的设备文件机制拿不到读偏移，无法让 `cat` 正确读到文件末尾，所以这里统一用系统调用实现，用户程序只负责格式化输出。以后可以在此基础上实现简易的 procfs。

### 4.2 新增与修改的系统调用

| 编号 | 用户态函数 | 返回的信息 | 内核实现 |
| --- | --- | --- | --- |
| 35（扩展） | `sys_memstat(memstat_t *)` | 在原有字段末尾增加 `total_kernel_pages`、`total_user_pages` | `pmem_init` 记录两个区域的初始页数，`pmem_total` 读取 |
| 43 | `sys_uname(utsname_t *)` | 系统名 `Astra`、主机名 `astra`、版本 `1.0-contest`、构建时间、架构 `riscv64`、CPU 核数 | 内核常量，构建时间来自编译器的 `__DATE__`、`__TIME__` |
| 44 | `sys_procinfo(slot, procinfo_t *)` | 第 `slot` 个进程表槽位的 pid、父进程 pid、状态、MLFQ 级别、进程名、累计 CPU 滴答、地址空间大小；槽位空闲时 pid 为 0；`slot` 越界返回 -1 | `proc_info`，持有该进程的锁读取 |
| 45 | `sys_statfs(statfs_t *)` | 块大小、数据区总块数、空闲块数、inode 总数、空闲 inode 数 | 位图空闲计数（见 4.4） |
| 46 | `sys_kill(pid)` | 成功 0；进程不存在、已经是僵尸、或者是 1 号进程时返回 -1 | `proc_kill`（见 4.3） |
| 47 | `sys_uptime()` | 开机以来的时钟滴答数（1 滴答约 0.1 秒） | `timer_get_ticks` |
| 48 | `sys_waitpid(pid, &status, options)` | 等待指定子进程（`pid` 为 -1 时等待任意子进程）；`options` 为 `WAIT_NOHANG` 时不阻塞，子进程都还没退出就返回 0；没有符合条件的子进程返回 -1 | `proc_waitpid`，原来的 `proc_wait` 等于 `proc_waitpid(-1, addr, false)`（见 4.6） |

`ps` 的用法是从槽位 0 开始循环调用 `procinfo`，直到返回 -1。这样用户程序不需要知道进程表有多大，也不需要预先知道有哪些 pid。

进程名在 `exec` 时设置（程序路径的最后一级），所以 `ps` 显示的是 `sh`、`test_9` 这样的名字。1 号进程（initcode）没有经过 `exec`，名字为空，显示为 `(init)`。

“地址空间大小”（VSZ）= 代码+数据+堆的页数 + 用户栈页数 + 所有 mmap 区域的页数，和 Linux `ps` 的 VSZ 含义相同。它包括还没有真正分配的懒分配页，所以不是实际占用的物理内存（RSS）。
这些字段由进程自己修改，读取时没有加它的锁，读到的值可能稍有滞后，但只是显示用途。这里刻意不去遍历其他进程的页表：那个进程可能正在 `exec` 中替换并释放旧页表，遍历它不安全。

### 4.3 kill 的实现

**原来的状况**：进程只能自己 `exit`，或者因为非法访问被内核终止，没有办法终止另一个进程。

**设计**：和 xv6、Linux 的思路一样，`kill` 不直接销毁目标进程。目标进程可能正在另一个核上运行，或者正在内核里持有锁，直接回收它的资源很危险。所以只做标记，让目标进程在安全的地方自己退出。

```
proc_kill(pid):                                  (持有目标进程的锁)
    找到进程, 设置 p->killed = 1
    如果它正在睡眠: 改为 RUNNABLE 并放入就绪队列 (SCHED_WAKEUP)

trap_user_return():                              (每次从内核返回用户态之前)
    if p->killed:  proc_exit(-1)
```

目标进程处于不同状态时的效果：

| 目标进程的状态 | 什么时候退出 |
| --- | --- |
| 在用户态执行（例如死循环） | 下一次时钟中断（最多 0.1 秒）陷入内核，返回用户态之前发现标记，退出 |
| 就绪，等待调度 | 被调度后返回用户态之前退出 |
| 在可中断的等待中睡眠 | 被 `proc_kill` 唤醒；等待循环检查到标记后提前返回，系统调用结束，返回用户态之前退出 |
| 在磁盘 I/O 或睡眠锁上等待 | 被唤醒后发现条件仍不满足，继续等待；I/O 完成、系统调用结束后才退出（相当于 Linux 的不可中断睡眠 D 状态） |

**可中断的等待**：每一处 `proc_sleep` 都在 `while (条件不满足)` 循环里，所以被 `kill` 唤醒后它们会重新检查条件，如果没有额外处理，会继续睡下去。下面这些等待循环增加了“已被 kill 就提前返回”的检查：

| 等待 | 位置 | 被 kill 时的返回 |
| --- | --- | --- |
| 读空管道 | `pipe_read` | 返回 0 |
| 写满管道 | `pipe_write` | 返回已写入的字节数 |
| 读控制台 | `cons_read` | 返回已读到的字节数 |
| 带超时等待控制台 | `cons_wait` | 返回当前可读的字节数 |
| `sleep` | `timer_wait` | 提前结束 |
| 等待子进程 | `proc_wait` | 返回 -1 |

磁盘 I/O（`virtio`）和睡眠锁的等待保持不可中断：它们很快就会结束，中途放弃反而可能让缓冲区或磁盘请求处于不一致的状态。

被 kill 的进程退出码为 -1（和因非法访问被终止的进程相同），`wait` 能拿到这个值。（第 7 章引入信号机制后，kill 改为发送 `SIGKILL`，退出码改为 137；`killed` 标记被待处理信号位图取代。）1 号进程（initcode，所有孤儿进程的收养者）不能被 kill。

### 4.4 文件系统空闲计数（df）

**原来的状况**：超级块里只有总块数和 inode 总数。要知道还剩多少空间，只能扫描位图：数据区有 1310720 个块，数据位图占 40 个块，每次 `df` 都扫描一遍太慢。

**现在**：`fs/bitmap.c` 维护两个计数 `free_blocks`、`free_inodes`。
- 挂载时（`fs_init` 的最后一步 `bitmap_count_init`）扫描一遍两个位图，统计其中的 0 位，作为初值。整字节为 0 时一次计 8 个。
- 之后 `bitmap_alloc_block`、`bitmap_alloc_inode` 成功时计数减 1，`bitmap_free_block`、`bitmap_free_inode` 时加 1，用原子操作修改。
- `statfs` 直接读计数，O(1)。

lab7/lab8 的测试模式（`TEST=1~7`）不做这次扫描：扫描会把位图块读进缓冲区，改变缓冲区的使用情况，影响 lab7 LRU 测试的输出。这种模式下 `statfs` 返回 -1。

### 4.5 命令一览

| 命令 | 用法 | 说明 |
| --- | --- | --- |
| `uname` | `uname [-a \| -s \| -n \| -r \| -v \| -m]` | 默认显示系统名；`-a` 显示全部 |
| `free` | `free` | 内核区、用户区和合计的总量、已用、空闲（KB），以及累计的 COW、懒分配缺页次数 |
| `df` | `df` | 磁盘数据区容量（KB）、已用、可用、使用率，以及 inode 总数、已用、空闲 |
| `ps` | `ps` | 每个进程的 PID、PPID、状态（`R` 运行、`r` 就绪、`S` 睡眠、`Z` 僵尸）、MLFQ 级别、CPU 时间（秒）、VSZ（KB）、名字 |
| `kill` | `kill pid...` | 终止进程（第 7 章起支持 `kill -INT pid`、`kill -TERM -pgid` 等） |
| `uptime` | `uptime` | 运行时间和当前进程数 |
| `sleep` | `sleep N`、`sleep N.M` | 睡眠 N 秒（支持一位小数，时钟精度 0.1 秒），配合 `&` 可以造一个后台进程来测试 `ps` 和 `kill` |

在 QEMU 中的实际输出：

```
/ $ uname -a
Astra astra 1.0-contest built Dec 10 2026 13:44:32 riscv64 (2 CPUs)
/ $ free
(KB)         total      used      free
kernel        4096       836      3260
user        125216        52    125164
Mem         129312       888    128424
page faults: 24 copy-on-write, 0 lazy allocation
/ $ df
Filesystem     1K-blocks      Used Available Use%   Inodes  IUsed   IFree Mounted on
virtio-disk       5242880       400   5242480   0%    65536     39   65497 /
/ $ ps
  PID  PPID S PRI   TIME      VSZ NAME
    1     0 S   0    0.0        8 (init)
    2     1 S   0    0.0       32 sh
    9     2 R   0    0.0       12 ps
/ $ uptime
up 10.1 s, 3 processes (1 running or runnable)
```

`kill 1`、`kill 999`、`kill abc` 都输出错误提示；不带参数时输出用法。

为了让表格对齐，用户库 `help.c` 新增了 `put_col`（左对齐输出字符串）和 `put_num`（右对齐输出整数）。`fprintf` 不支持指定宽度。

### 4.6 shell 后台任务（`&`）与 `waitpid`

**原来的状况**：shell 启动一行命令的所有阶段后，调用 `wait` 的次数等于启动的进程数，等它们全部结束才显示下一个提示符。`wait` 收到的是任意一个结束的子进程。

**为什么不能只是“不调用 wait”**：
1. 后台进程结束后会变成僵尸进程，一直占着进程表槽位，必须有人回收；但 shell 不能为了回收它而阻塞。
2. 有后台进程之后，前台的 `wait` 可能先收到一个刚结束的后台进程，把它当成前台命令的一个阶段，结果前台命令还没跑完，提示符就回来了。

所以新增了系统调用 `waitpid(pid, &status, options)`，解决这两个问题：

| shell 的用法 | 作用 |
| --- | --- |
| 前台：对本行启动的每个 pid 调用 `waitpid(pid, &status, 0)` | 只等这些进程，后台进程即使先结束也不会被误收 |
| 每次显示提示符之前：循环调用 `waitpid(-1, &status, WAIT_NOHANG)`，直到返回 0 或 -1 | 回收所有已经结束的后台进程，不阻塞 |

内核实现：`proc_wait` 原来的循环加上两个条件。遍历子进程时跳过 pid 不匹配的；有符合条件的子进程但都还没退出时，如果是 `nohang` 就直接返回 0，不睡眠。原来的 `wait` 系统调用不变（等于 `waitpid(-1, addr, 0)`），教师的测试程序不受影响。

**shell 的任务表**：
- 一个后台任务就是一条以 `&` 结尾的命令行，可以是多个阶段的管道。最多 8 个任务，编号是槽位下标 + 1，和 bash 一样优先使用最小的空闲编号。
- 启动时输出 `[编号] 最后一个阶段的pid`。
- 回收到一个 pid 时，找到它所属的任务，剩余阶段数减 1。全部阶段都回收后，按最后一个阶段的退出码报告：0 为 `Done`，-1 为 `Killed`（被 kill 或者非法访问），其他为 `Exit N`。
- 内置命令 `jobs` 先回收一次，再列出还在运行的任务。
- 后台任务第一个阶段的标准输入改为 `/dev/null`（除非有 `<` 重定向），否则它会和 shell 抢键盘输入。bash 在没有作业控制时也是这么做的。
- 结束报告在下一次显示提示符时输出，和 bash 一样。shell 在等待键盘输入的时候不会被打断。

在 QEMU 中的实际输出：

```
/ $ sleep 100 &
[1] 3
/ $ sleep 0.3 &
[2] 4
/ $ jobs
[2]  Done      sleep 0.3
[1]  Running   sleep 100
/ $ kill 3
[1]  Killed    sleep 100
/ $ jobs
/ $ cat | wc &
[1] 6
/ $ 0 0 0                      ← cat 的输入是 /dev/null, 立即结束
/ $ echo bg >o.txt &
[1] 12
/ $ cat o.txt
bg
[1]  Done      echo bg >o.txt
/ $ echo hi & echo x
ERROR: sh: syntax error         ← & 只能在行尾
```

### 4.7 测试：`test_9`

运行：`make run PROG=test_9`，实际输出 20 项全部 `[ ok ]`：

| 检查项 | 验证的内容 |
| --- | --- |
| `uname` 返回 `Astra`、`riscv64`、2 个 CPU | uname |
| 总页数有效，空闲 ≤ 总量 | memstat 扩展 |
| 写一个 32KB 的文件，空闲块少 8 个、空闲 inode 少 1 个；删除后恢复 | statfs 计数随分配/释放正确增减 |
| 在进程表中找到自己，名字 `test_9`、状态 RUNNING；`slot` 越界返回 -1 | procinfo |
| `sleep(5)` 前后 `uptime` 增加约 5 个滴答 | uptime |
| kill 不存在的 pid、kill 1 号进程都失败 | kill 的参数检查 |
| 子进程出现在进程表中，父进程 pid 正确 | procinfo 的 ppid |
| kill 一个在用户态死循环的子进程，`wait` 得到它、退出码 -1（第 7 章起为 137） | 返回用户态前退出 |
| 长时间 `sleep` 的子进程显示为 SLEEPING，kill 后立即退出 | 唤醒 + `timer_wait` 提前结束 |
| kill 一个阻塞在管道读上的子进程 | 唤醒 + `pipe_read` 提前返回 |
| 被 kill 的子进程 wait 之后不再出现在进程表中 | 资源正常回收 |
| 子进程还在运行时 `waitpid(WAIT_NOHANG)` 返回 0 | 不阻塞的等待 |
| 先退出的是另一个子进程，`waitpid(slow)` 仍然等到 slow，退出码 7 | 只等待指定的 pid |
| 另一个子进程还在，`waitpid(-1)` 收到它，退出码 3 | 没有被误收 |
| 没有子进程时 `waitpid(-1, WAIT_NOHANG)` 返回 -1 | 和“有子进程但还没退出”区分开 |

### 4.8 限制

- 只有“终止”一种效果，没有信号机制：没有 `SIGINT`、`SIGSTOP`，也不能注册信号处理函数，所以 shell 里按 Ctrl-C 还不能中断前台程序。（信号、进程组和 Ctrl-C 已在第 7 章实现）
- 没有作业控制：没有 `fg`、`bg`、`Ctrl-Z`，后台任务不能切回前台；也没有进程组，`kill` 一次只能终止一个进程。（进程组已在第 7 章实现，作业控制仍未实现）
- `ps` 显示的是 VSZ，不是实际占用的物理内存（RSS）。
- 在磁盘 I/O 中的进程要等 I/O 完成才会退出。

## 5 Rust 模块（一）：构建接入

### 5.1 目标与方式

Astra 的主体仍然是 C，Rust 用来编写边界清晰的模块。本节是第一步：把 Rust 接入内核构建，打通 C 与 Rust 的双向调用、输出和 panic，后续的 Rust 模块都建立在它上面。

接入方式是**静态链接进同一个内核**，不是单独的程序：

```
src/kernel/**/*.c, *.S ──gcc──► *.o ───────────┐
                                                ├──ld──► kernel-qemu.elf（QEMU -kernel 直接加载）
src/kernel/rust/       ──cargo──► libastra_rs.a ┘
```

- Rust 部分是一个 `no_std` 的 crate，编译产物是静态库 `libastra_rs.a`（一组目标文件），作用和 gcc 编出的 `.o` 一样。
- `ld` 把 C 的目标文件和这个静态库链接成一个 kernel.elf。链接之后，Rust 函数和 C 函数处在同一个地址空间，互相调用就是普通的函数调用，没有额外开销。
- 内核的加载方式不变，和磁盘映像无关（磁盘映像里放的是 `/bin`、`/test` 下的用户程序）。

### 5.2 构建流程

`make` 在链接内核之前执行：

```bash
cd src/kernel/rust && cargo build --release --target riscv64gc-unknown-none-elf --target-dir <仓库>/target/qemu/rust
```

- cargo 每次都会被调用，由它自己判断源码是否变化；没有变化时几乎不耗时。产物放在 `target/` 下，`make clean` 会一并清理。
- `rust-toolchain.toml` 指定 stable 工具链和 `riscv64gc-unknown-none-elf` 目标，装有 rustup 的机器会自动补装这个目标。
- 非交互 shell 的 `PATH` 里可能没有 `~/.cargo/bin`，Makefile 找不到 `cargo` 时会退回 `$(HOME)/.cargo/bin/cargo`，也可以用 `make CARGO=...` 指定。
- `make run RUST=0`：不编译 Rust，也不定义 `ASTRA_RUST`，内核完全由 C 构成，供没有 Rust 工具链的环境使用。和其他对照开关一样，切换前要 `make clean`。

为了让两种语言编出的代码能链接在一起，Rust 的编译参数（`src/kernel/rust/.cargo/config.toml`）和 C 一一对应：

| C（`common.mk`） | Rust | 含义 |
| --- | --- | --- |
| `-march=rv64gc -mabi=lp64d` | 目标 `riscv64gc-unknown-none-elf` | 指令集与调用约定（双精度浮点 ABI）一致，否则 `ld` 拒绝链接 |
| `-mcmodel=medany` | `-C code-model=medium` | 内核位于 `0x80200000`，地址用 PC 相对方式生成 |
| `-fno-omit-frame-pointer` | `-C force-frame-pointers=yes` | 保留帧指针，方便 gdb 回溯 |
| `-ffreestanding -nostdlib` | `#![no_std]`，只用 `core` | 不依赖操作系统和 C 库 |
| — | `panic = "abort"` | 内核没有栈展开机制 |

**`--gc-sections`**：Rust 的 `core` 库是预编译的，按函数分节。直接链接时，被引用到的目标文件会整体进入内核，其中包括浮点数格式化、解析等用不到的代码（还有 22KB 的 `.eh_frame` 栈展开表）。内核链接加上 `--gc-sections` 后，没有被引用的节都会被丢弃。实测内核的 text 段（`riscv64-linux-gnu-size`）如下：

| 构建 | text（字节） |
| --- | --- |
| RUST=1，不加 `--gc-sections` | 236332 |
| RUST=1，加 `--gc-sections` | 59675 |
| RUST=0，加 `--gc-sections` | 55379 |

也就是说，目前的 Rust 部分（含用到的 `core::fmt`）只让内核增大约 4.3KB。对 C 部分，`--gc-sections` 只丢掉了 QEMU 下没有被引用的 `sdio.c`（VisionFive2 的 SD 卡驱动）。

### 5.3 C 与 Rust 之间的约定

- **C 调用 Rust**：Rust 用 `#[no_mangle] pub extern "C" fn` 导出函数，C 侧的声明集中在 `src/kernel/rust/mod.h`，并用 `#ifdef ASTRA_RUST` 包住，保证 `RUST=0` 时仍能编译。
- **Rust 调用 C**：在 `src/kernel/rust/src/ffi.rs` 里用 `extern "C"` 声明，签名必须与 C 的头文件一致。这些调用都是 `unsafe` 的，因为编译器无法检查 C 一侧的约定；`unsafe` 只出现在这些边界上，每处都注明了为什么安全。
- **不使用堆**：只用 `core`，不用 `alloc`，需要缓冲区时用栈上的定长数组。
- **不使用浮点**：内核在进程切换和 trap 时都不保存浮点寄存器，所以 C 和 Rust 的内核代码都不能使用浮点运算。用 `--gc-sections` 链接后，内核中浮点指令的数量为 0（用 `objdump` 检查）。
- **`memset` / `memmove` 改为标准签名**：Rust 编译出的代码会按标准 C 的签名调用 `memset(void *, int, size_t)` 和 `memmove(void *, const void *, size_t)`，并把内核自己的实现链接进来。原来 Astra 的版本是 `void memset(void *, uint8, uint32)`，长度只有 32 位，也没有返回值。现在改成 `void *memset(void *, int, unsigned long)` 和 `void *memmove(void *, const void *, unsigned long)`，实现逻辑不变，C 侧原有的调用不用改。

### 5.4 输出与 panic

- **`kprint!` / `kprintln!`**（`console.rs`）：支持 Rust 的 `{}` 格式化。格式化结果先写进栈上 256 字节的行缓冲 `LineBuf`，写满或结束时以 `printf("%s", buf)` 交给 C 输出。C 的 `printf` 持有 `print_lk`，所以不超过缓冲区长度的一行输出和 C 侧一样是原子的，不会被另一个核的输出打断。
- **panic**（`panic.rs`）：Rust 代码里的数组越界、`unwrap` 失败等都会进入 `#[panic_handler]`。它把「文件:行号: 信息」格式化到栈上的缓冲区，然后调用 C 的 `panic()`，表现与 C 侧 `assert` 失败一致：打印 `panic! ...` 后停机。缓冲区放在栈上，两个核同时 panic 时互不干扰。

启动时，boot hart 在 `print_init()` 之后调用 Rust 导出的 `rust_init()`，打印一行信息，证明 C → Rust → C 的调用链路是通的。

### 5.5 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/rust/Cargo.toml` | crate 配置：静态库、`panic = "abort"`、保留调试信息 |
| `src/kernel/rust/.cargo/config.toml` | 目标平台与编译参数 |
| `src/kernel/rust/rust-toolchain.toml` | 工具链版本与目标 |
| `src/kernel/rust/src/lib.rs` | crate 入口，导出 `rust_init` |
| `src/kernel/rust/src/ffi.rs` | Rust 调用的 C 函数声明 |
| `src/kernel/rust/src/console.rs` | `LineBuf`、`kprint!`、`kprintln!` |
| `src/kernel/rust/src/panic.rs` | panic 处理 |
| `src/kernel/rust/mod.h` | C 侧对 Rust 导出函数的声明 |
| `src/kernel/main.c` | 启动时调用 `rust_init()` |
| `src/kernel/lib/utils.c` | `memset` / `memmove` 改为标准签名 |
| `Makefile` | cargo 构建、`RUST` 开关、`CARGO` 路径、内核链接加 `--gc-sections` |

### 5.6 测试

**启动**（`make run`）：OpenSBI 之后的输出为

```
cpu 0 is booting with OpenSBI!
rust: astra_rs 0.1.0 linked into kernel (no_std, core only)
cpu 1 is booting with OpenSBI!
```

随后进入 `/bin/sh`，`echo`、`ls /bin` 正常。

**panic 路径**：临时在 `rust_init` 里加入一次越界访问（`[1u8; 4]` 用 `black_box(7)` 作下标，避免被编译期检查出来），启动输出为

```
rust: astra_rs 0.1.0 linked into kernel (no_std, core only)
panic! rust: src/lib.rs:28: index out of bounds: the len is 4 but the index is 7
```

越界被 Rust 的边界检查拦下，经 C 的 `panic()` 停机，没有发生越界读写。验证后已删除这段临时代码。

**完整回归**：`RUST=1`（默认）和 `RUST=0` 各跑一轮，每项都先 `make clean` 再构建运行，用脚本通过管道发送键盘输入（test_1 输入 `abc`，test_4 依次回答 4 个问题）。结果如下：

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9 | 全部输出 `test sucess`，无 FAIL | 全部输出 `test sucess`，无 FAIL |
| `TEST=1`（lab7） | 输出 `hello, world!` | 输出 `hello, world!` |
| `TEST=4`（lab8） | 输出 `test end` | 输出 `test end` |
| 启动时的 `rust:` 行 | 每项都出现 1 次 | 不出现 |


### 5.7 限制

- 本节只是基础设施，Rust 承担的内核功能见后续章节。
- 评测环境需要 Rust 工具链和 `riscv64gc-unknown-none-elf` 目标才能编译默认配置；没有时可以用 `RUST=0`。
- Rust 调用 C 的函数签名靠手写保持一致，没有用 bindgen 自动生成。

## 6 Rust 模块（二）：ELF 解析

### 6.1 基础版本的逻辑与问题

`exec` 的流程（`src/kernel/proc/exec.c`）是：读 ELF 头 → 逐个读程序头 → 对每个 LOAD 段增长用户堆并映射页面 → 从文件读入段内容 → 准备用户栈。基础版本的 C 代码把「解析、校验文件头」和「读文件、改页表」混在一起，校验也不完整：

- ELF 头只检查了魔数和程序头大小，没有检查位数（class）、字节序、文件类型、机器类型。
- `prepare_heap` 用 `uint32 off` 遍历程序头表，而 `ph_off` 是 64 位，会被截断；`load_segment` 也把 64 位的段偏移截断成 `uint32`。
- 检查了段偏移加长度是否溢出，但没有检查段内容是否在文件内。`load_segment` 读不够字节时直接 `panic`，**一个被截断的可执行文件就能让内核停机**。
- 没有检查入口地址是否落在可执行段里，也没有要求至少有一个 LOAD 段。

这些都是「用不可信输入里的数字做偏移、长度、地址运算」的问题，C 里每一处都要手写检查，漏一处就是漏洞。这正是 Rust 擅长的部分。

### 6.2 分工

```
proc_exec (C)
  ├─ 读文件开头至多 4KB 到一个内核页 ──► rs_elf_parse (Rust)：校验 + 解析，输出段表 elf_image_t
  │                                        失败返回错误码，C 打印原因并让 exec 返回 -1
  ├─ prepare_heap_rs (C)：按段表增长堆、映射页面、读入段内容
  └─ prepare_stack (C)：不变
```

- **Rust 只做纯计算**：输入是一段字节和文件大小，输出是一张已经验证过的段表。它不碰 inode、页表和锁，所以可以在宿主机上做单元测试。
- **C 只做 I/O 和页表**：拿到的段表已经保证地址页对齐、递增不重叠、段内容完整地在文件内，`load_segment` 不会再读不够。
- `RUST=0` 时仍然编译 C 的解析代码，作为对照。C 版只修了安全问题（见下），格式层面的完整校验是 Rust 版独有的。
- **C 侧的安全修复（两种构建都受益）**：`load_segment` 先检查段内容是否完整地在文件内（在 64 位上比较），读不够时返回错误、让 exec 失败，不再 `panic`。Rust 路径下这一步按理不会失败，仍然检查返回值，作为纵深防御。`RUST=0` 的 C 解析器另外改为：程序头表必须完整地在文件内，遍历偏移用 64 位，不再截断成 `uint32`。

### 6.3 接口

C 与 Rust 共用的结构体在 `src/kernel/rust/mod.h` 和 `elf.rs` 中各定义一次，两边都有大小断言（C 的 `_Static_assert`、Rust 的 `const assert!`），布局不一致时编译失败。

```c
typedef struct elf_seg {
    uint64 va, mem_size;      // 段地址（页对齐）与内存大小
    uint32 off, file_size;    // 段内容在文件中的位置（已确认在文件内）
    uint32 flags, _pad;       // p_flags，由 C 换算成页表权限
} elf_seg_t;

typedef struct elf_image {
    uint64 entry;             // 入口（已确认落在可执行段内）
    uint32 nseg, _pad;
    elf_seg_t seg[ELF_MAX_SEGS];   // ELF_MAX_SEGS = 8
} elf_image_t;

int rs_elf_parse(const uint8 *buf, uint64 buf_len, uint64 file_size,
                 uint64 va_min, uint64 va_max, elf_image_t *out);  // 0 或负数错误码
const char *rs_elf_strerror(int code);
```

用户段的地址范围由 C 传入：`va_min = USER_BASE`；`va_max` 取 `MMAP_BEGIN` 与 `USER_BASE + 0xFFFFF000` 中较小的一个，后者是因为 `uvm_heap_grow` 的长度参数是 `uint32`。

### 6.4 校验项

| 检查 | 错误信息 | 基础版本 |
| --- | --- | --- |
| 长度至少 64 字节 | `file too short for an ELF header` | 有 |
| 魔数 `\x7fELF` | `bad magic number` | 有 |
| 64 位、小端、版本 1 | `not a 64-bit ELF` / `not little-endian` / `bad ELF version` | 无 |
| `e_type == ET_EXEC` | `not an executable (e_type != ET_EXEC)` | 无 |
| `e_machine == EM_RISCV` | `not a RISC-V binary` | 无 |
| 程序头大小为 56 | `bad program header entry size` | 有 |
| 程序头数量 1 ~ 64 | `bad number of program headers` | 无 |
| 程序头表在文件内（64 位运算，溢出即拒绝） | `program header table outside the file` | 部分（偏移被截断为 32 位） |
| 程序头表在读入的前 4KB 内 | `program header table not in the first page` | — |
| `filesz <= memsz` | `segment file size larger than memory size` | 有 |
| 段内容在文件内 | `segment data outside the file` | 无（读不够时 panic） |
| 段地址页对齐 | `segment address not page aligned` | 有 |
| 段在用户地址范围内、`va + memsz` 不溢出 | `segment address out of user range` | 部分 |
| 段按地址递增、不重叠 | `segments overlap or are not sorted` | 有 |
| LOAD 段不超过 8 个、至少 1 个 | `too many loadable segments` / `no loadable segment` | 无 |
| 入口在可执行段内 | `entry point not in an executable segment` | 无 |

### 6.5 Rust 的写法如何避免这类错误

- **读取字段**：所有字段都通过 `buf.get(off..off + N)` 读取，越界得到 `None`，再转换成错误码，不可能读到缓冲区外面。
- **算术**：偏移和长度的加法都用 `checked_add`，溢出就拒绝；64 位转 32 位用 `u32::try_from`，超出范围就拒绝，不会被悄悄截断。
- **错误处理**：每一项检查失败都用 `?` 提前返回带原因的错误，`exec` 把原因打印出来（`exec <路径>: rejected: <原因>`），便于定位。
- **`unsafe`**：整个模块只有两处，都在 C 接口函数里：把 C 传来的指针变成切片，以及把结果写回 C 的结构体。每处都注明了 C 一侧要保证什么。解析逻辑本身没有 `unsafe`。

### 6.6 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/rust/src/elf.rs` | 校验与解析、错误码、C 接口、宿主机单元测试 |
| `src/kernel/rust/mod.h` | `elf_seg_t` / `elf_image_t` 与函数声明 |
| `src/kernel/proc/exec.c` | `parse_elf`（读入文件开头并调用 Rust）、`prepare_heap_rs`（按段表载入）；`load_segment` 读不够时返回错误而不是 panic；C 解析器不再截断偏移；`seg_perm` 由两条路径共用；`#ifdef ASTRA_RUST` 选择实现 |
| `src/kernel/rust/src/lib.rs` | 测试时启用 std，不编译依赖 C 的部分 |
| `src/user/test_10.c` | 畸形 ELF 测试 |

### 6.7 测试

**宿主机单元测试**：`elf.rs` 是纯函数，可以在 x86-64 上直接测试：

```bash
cd src/kernel/rust && cargo test --target x86_64-unknown-linux-gnu
```

构造了一个与 Astra 用户程序布局相同的最小 ELF，分 4 组测试：合法文件、ELF 头错误、截断与溢出、段布局错误。实测结果为 `test result: ok. 4 passed; 0 failed`。

**`test_10`**：以 `/bin/echo` 为样本，每个用例改坏一个字段（或截断文件）后写成 `/t10.elf`，再 fork 一个子进程去 exec 它。exec 失败时子进程以 100 退出（判定为「被拒绝」）；exec 成功时 echo 会运行，或者程序跑起来后触发异常被杀死（退出码 -1）。除用例 0 外都应该被拒绝。`test_10 <编号>` 只运行一个用例。

`RUST=1` 下运行 `make run PROG=test_10`，18 个用例全部通过（`all 18 cases passed, kernel still alive`），每个被拒绝的用例都打印了原因。作为对照，在 `RUST=0` 下从 shell 逐个运行 `/test/test_10 <编号>`，分别测了两个版本的 C 解析器：基础版本的（提交 `fb79028`，即本节 C 侧修复之前）和修复后的。实测结果如下：

| 用例 | Rust（RUST=1） | 基础版本的 C（修复前） | 修复后的 C（RUST=0） |
| --- | --- | --- | --- |
| 0 原样复制 `/bin/echo` | 正常运行 | 正常运行 | 正常运行 |
| 1 魔数错误 | 拒绝：`bad magic number` | 拒绝 | 拒绝 |
| 2 32 位 class | 拒绝：`not a 64-bit ELF` | **接受**，程序运行 | **接受**，程序运行 |
| 3 大端 | 拒绝：`not little-endian` | **接受**，程序运行 | **接受**，程序运行 |
| 4 `ET_DYN` | 拒绝：`not an executable` | **接受**，程序运行 | **接受**，程序运行 |
| 5 机器类型 x86-64 | 拒绝：`not a RISC-V binary` | **接受**，程序运行 | **接受**，程序运行 |
| 6 没有程序头 | 拒绝：`bad number of program headers` | **接受**，运行即 `Instruction page fault` 被杀死 | **接受**，运行即 `Instruction page fault` 被杀死 |
| 7 程序头大小错误 | 拒绝：`bad program header entry size` | 拒绝 | 拒绝 |
| 8 程序头表在文件外 | 拒绝：`program header table outside the file` | 拒绝 | 拒绝 |
| 9 程序头偏移 ≥ 4GB | 拒绝：`program header table outside the file` | 拒绝（碰巧，见下） | 拒绝 |
| 10 文件在段中间被截断 | 拒绝：`segment data outside the file` | **内核 panic**：`panic! load_segment: read fail!` | 拒绝 |
| 11 段偏移 ≥ 4GB | 拒绝：`segment data outside the file` | **接受**，偏移被截断成原值，程序照常运行 | 拒绝 |
| 12 `filesz > memsz` | 拒绝 | 拒绝 | 拒绝 |
| 13 `va + memsz` 溢出 | 拒绝：`segment address out of user range` | 拒绝 | 拒绝 |
| 14 段地址不对齐 | 拒绝：`segment address not page aligned` | 拒绝 | 拒绝 |
| 15 两个段重叠 | 拒绝：`segments overlap or are not sorted` | 拒绝 | 拒绝 |
| 16 入口在不可执行段 | 拒绝：`entry point not in an executable segment` | **接受**，运行即 `Instruction page fault` 被杀死 | **接受**，运行即 `Instruction page fault` 被杀死 |
| 17 段在内核高地址 | 拒绝：`segment address out of user range` | 拒绝 | 拒绝 |

- **基础版本的 C** 有 7 个用例处理不当，其中用例 10 让整个内核停机。用例 9 虽然也被拒绝，但从代码看并不是因为检查到了偏移非法：偏移被截断成 `0x40` 后，循环先按真实的程序头载入了各个段，然后继续把后面的字节（代码、数据）当作程序头读取，直到碰上不合法的「程序头」或读出文件末尾才失败。被拒绝只是碰巧。
- **修复后的 C** 处理好了 9、10、11 这三个与偏移、长度、截断有关的用例，任何用例都不会再让内核停机。剩下的 2～6 和 16 属于格式层面的校验：这些文件要么能运行，要么运行后只是进程自己被杀死，不影响内核。C 版有意没有补这些检查。
- **Rust** 18 个用例全部正确拒绝。

**完整回归**：两种构建各跑一轮（每项先 `make clean`）：

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9 | 全部 `test sucess`，无 FAIL | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess`，18 个用例全部通过 | 用例 2～6、16 共 6 个 FAIL（`6 of 18 cases failed`，`test fail`），与上表一致；内核没有 panic，跑完全部用例 |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |


### 6.8 限制

- 程序头表必须位于文件的前 4KB 内（`ld` 生成的程序头表紧跟在 ELF 头之后，Astra 的所有程序都满足）。
- 每次 exec 都多申请、释放一个内核页作为读入缓冲区。
- `RUST=0` 时的 C 解析器只修了安全问题，不做格式层面的校验（上表用例 2～6、16）。
- 段的权限换算、页面映射和文件读取仍在 C 中，Rust 只保证传给它们的数字是合法的。

## 7 信号机制与 Ctrl-C

### 7.1 基础版本与拓展四的状况

- 基础版本没有任何进程间的异步通知，进程只能自己 `exit`，或者因非法访问被内核终止。
- 拓展四加入了 `kill`：在目标进程上设置 `killed` 标记，叫醒正在睡眠的目标；目标在返回用户态之前退出；6 处等待循环（管道读写、控制台读、`cons_wait`、`sleep`、`wait`）发现标记后提前返回。但它只有「终止」这一种效果。
- 控制台把 Ctrl-C 当作普通字符。shell 读命令行时自己处理 Ctrl-C（放弃本行），可一旦前台程序跑起来（例如 `sleep 100`、`cat`、死循环），就**没有办法中断它**：Astra 只有一个终端，没法另开一个去 kill。

### 7.2 现在的逻辑（概述）

把 kill 的「标记 + 叫醒 + 返回用户态前处理」推广成通用的信号机制，再在它之上实现 Ctrl-C：

1. **信号**：发送方只在目标上标记待处理信号并叫醒它；目标进程在返回用户态之前处理（投递）。处理方式有三种：默认动作（终止，退出码 `128 + 信号号`）、忽略、用户处理函数。
2. **用户处理函数**：内核把被打断时的用户现场压到用户栈上，让进程「返回」到处理函数；处理函数返回时经过用户库的 `__sigreturn` 桩代码调用 `sigreturn`，内核恢复现场，进程回到被打断的地方继续执行。
3. **进程组与前台进程组**：shell 把一行命令启动的全部进程放进一个新的进程组，并把控制台的前台进程组设为它；Ctrl-C 只向前台进程组发 `SIGINT`，不会打到 shell 自己和后台任务。

原来的 kill 就是发送 `SIGKILL`，6 处可中断的等待循环的代码不用修改，只是把检查的条件从 `killed` 换成「有需要立即处理的信号」。

### 7.3 信号与默认动作

编号与 Linux 一致：

| 编号 | 名称 | 默认动作 | 能否捕获、忽略 | 来源 |
| --- | --- | --- | --- | --- |
| 2 | `SIGINT` | 终止（退出码 130） | 能 | Ctrl-C、`kill -INT` |
| 9 | `SIGKILL` | 终止（退出码 137） | 不能，也不能被屏蔽 | `kill`（不带信号参数时的默认值） |
| 10 / 12 | `SIGUSR1` / `SIGUSR2` | 终止（138 / 140） | 能 | 测试与演示 |
| 15 | `SIGTERM` | 终止（退出码 143） | 能 | `kill -TERM` |

退出码采用 shell 的惯例 `128 + 信号号`（bash 中 Ctrl-C 后 `$?` 是 130），父进程从 `wait` 的退出码就能知道子进程是被哪个信号终止的。因非法访问被内核终止的进程仍然是 -1。

### 7.4 数据结构

`proc_t` 新增的字段（由进程锁 `p->lk` 保护），原来的 `killed` 字段删除：

```c
uint32 sig_pending;          // 待处理的信号 (位图, 第 sig 位)
uint32 sig_blocked;          // 屏蔽的信号: 执行某信号的处理函数期间屏蔽它自己, 防止嵌套
uint64 sig_handler[NSIG];    // SIG_DFL(0) / SIG_IGN(1) / 用户处理函数地址
uint64 sig_restorer;         // 处理函数返回后跳到的用户态桩代码 __sigreturn 的地址
int    pgid;                 // 进程组号
```

投递时压到用户栈上的现场：

```c
typedef struct sigframe {
    uint64 regs[31];   // trapframe 中从 ra 到 t6 的 31 个用户寄存器
    uint64 epc;        // 被打断的用户 pc
    uint32 blocked;    // 进入处理函数之前的屏蔽位图
    uint32 sig;
} sigframe_t;
```

控制台 `console_t` 新增 `fg_pgid`，记录前台进程组。

### 7.5 关键流程

#### (a) 发送：`proc_signal(pid, sig)`

```
pid > 0: 目标是这个进程; pid < 0: 目标是进程组 -pid 的全部进程 (1 号进程不接收信号)
对每个目标 (持有它的锁):
    处理方式是 SIG_IGN 且不是 SIGKILL → 丢弃
    sig_pending |= 1 << sig
    目标在睡眠, 且这个信号没有被屏蔽 → 改为 RUNNABLE, 放进就绪队列
sig == 0 时只检查目标是否存在
```

发送方不碰目标的用户现场：目标可能正在另一个核上运行，或者正在内核里持有锁。

#### (b) 投递：`signal_deliver()`，在 `trap_user_return` 中返回用户态之前调用

```
取一个待处理且未被屏蔽的信号 (SIGKILL 优先, 其余按编号从小到大), 清掉它的 pending 位
    SIGKILL 或 SIG_DFL → proc_exit(128 + sig)
    SIG_IGN            → 丢弃 (信号发出之后才改成忽略的情况)
    用户处理函数:
        frame = { tf 中 ra~t6, epc, 原来的 sig_blocked, sig }
        sp = (tf->sp - sizeof(frame)) 向下按 16 字节对齐; 把 frame 写到用户栈 sp 处
        tf->sp = sp;  tf->epc = handler;  tf->a0 = sig;  tf->ra = sig_restorer
        sig_blocked |= 1 << sig            (处理期间屏蔽同一信号)
        写用户栈失败 (栈已不可用) → 按默认动作终止
```

- 一次只投递一个信号。其余的在下一次返回用户态时投递；`sigreturn` 本身也是一次系统调用，返回时会再检查。
- 投递放在关中断之前：写用户栈可能触发懒分配、写时复制或栈增长，`uvm_copyout` 会走缺页处理。
- 在用户态死循环的进程，下一次时钟中断（最多 0.1 秒）陷入内核，返回时就会处理信号。

#### (c) 返回：`__sigreturn` 与 `sigreturn`

```
用户态:  handler(sig) 执行 ret → 跳到 ra = __sigreturn
         __sigreturn:  li a7, SYS_sigreturn ; ecall      (汇编, 不能有移动 sp 的函数序言)
内核:    此时 tf->sp 正好指向 frame
         从用户栈读回 frame, 恢复 ra~t6 和 epc, sig_blocked = frame.blocked (去掉 SIGKILL)
         返回值 = 恢复出来的 a0
```

- 普通系统调用会把返回值写进 `a0`，这会覆盖刚恢复的 `a0`，所以 `sys_sigreturn` 直接返回恢复出来的 `a0`。
- `__sigreturn` 必须用汇编写：如果写成 C 函数，函数序言会移动 `sp`，内核就找不到 frame 了。
- 恢复时只写 trapframe 中用户自己本来就能设置的寄存器，给内核用的字段（内核页表、内核栈、陷入入口、hartid）不从用户栈读取。用户即使改写了栈上的 frame，也不能借此篡改内核状态。

#### (d) 被打断的系统调用

可中断的等待被信号打断时，返回已经完成的部分，然后系统调用结束，返回用户态时投递信号：

| 等待 | 被打断时的返回值 |
| --- | --- |
| 读空管道 / 读控制台 | 已读到的字节数（可能为 0） |
| 写满管道 | 已写入的字节数 |
| `sleep` | 提前返回 |
| `wait` / `waitpid` | -1 |

没有实现系统调用的自动重启（Linux 的 `SA_RESTART`）。捕获信号的程序如果需要，要自己重新调用，例如 `test_11` 里等待子进程时，`waitpid` 被打断就重试。只有「待处理且未被屏蔽」的信号才会打断等待：被屏蔽的信号要等处理函数返回后才投递，也不会打断处理函数里的等待。

#### (e) fork 与 exec

- fork：子进程继承处理方式、屏蔽位图和进程组，不继承待处理的信号。
- exec：用户处理函数恢复为 `SIG_DFL`（新程序里没有原来的函数），`SIG_IGN` 保持忽略。这与 POSIX 一致，shell 正是依靠这一点：它自己忽略 `SIGINT`，再在子进程里显式恢复默认动作。

### 7.6 Ctrl-C：进程组与前台进程组

Ctrl-C 到来时，内核要决定给哪些进程发 `SIGINT`。前台任务经常不止一个进程：管道 `cat | grep | wc` 有三个，前台程序自己也可能 fork 出子进程。同时 shell 自己和后台任务不能被打到。只记住「一个前台进程」做不到这些，所以引入进程组：

- 每个进程有 `pgid`，fork 时继承，所以前台程序后来 fork 出的子孙自动在组内。
- shell 为每一行命令新建一个进程组，组号是第一个阶段的 pid。子进程在 exec 之前调用 `setpgid(0, pgid)`，父进程也对它调用一次 `setpgid(pid, pgid)`，无论谁先运行，子进程 exec 之前都已经在组里（与 bash 的做法相同）。
- 前台任务启动后，shell 调用 `tcsetpgrp(pgid)` 把控制台的前台进程组交给它；`waitpid` 结束后再交还给 shell 自己。后台任务（`&`）从不成为前台。
- shell 启动时自成一组并忽略 `SIGINT`，fork 出的子进程在 exec 之前恢复默认动作。即使 Ctrl-C 落在「子进程已经启动、前台还没切换」的短暂窗口里，shell 也不会被杀死。

控制台的处理（`cons_edit`）：

| 模式 | Ctrl-C 的处理 |
| --- | --- |
| 行模式（普通程序读控制台） | 不放进输入缓冲区，丢弃正在编辑的半行，回显 `^C`，向 `fg_pgid` 组的全部进程发 `SIGINT` |
| 原始模式（shell 读命令行、vim） | 和其他字节一样交给程序，由程序自己处理（相当于 Linux 关闭了 `ISIG`） |

Ctrl-C 在 UART 中断里经过 `cons_edit`，此时持有 `cons.lk`。发信号要拿进程锁，所以 `cons_edit` 只记下前台组号，释放 `cons.lk` 之后再调用 `proc_signal`，避免两把锁形成环。

例子（`sleep 100 &` 之后运行 `cat big | grep a | wc`）：

```
进程            pgid
sh   (pid 2)     2      ← shell 自成一组, 忽略 SIGINT
sleep(pid 3)     3      ← 后台任务自己的组
cat  (pid 4)     4  ┐
grep (pid 5)     4  ├─ 前台这一行命令的组, 控制台 fg_pgid = 4
wc   (pid 6)     4  ┘
按 Ctrl-C → 4、5、6 号收到 SIGINT 退出; 2、3 号不受影响; shell 的 waitpid 返回后把 fg_pgid 改回 2
```

### 7.7 系统调用

| 编号 | 调用 | 说明 |
| --- | --- | --- |
| 46 | `kill(pid, sig)` | 修改：增加信号参数；`pid < 0` 表示进程组 `-pid`；`sig = 0` 只检查目标是否存在 |
| 49 | `signal(sig, handler, restorer)` | 新增：设置处理方式，返回原来的；`SIGKILL` 和非法信号返回 -1。用户库包装成 `signal(sig, handler)`，自动传入 `__sigreturn` |
| 50 | `sigreturn()` | 新增：只由 `__sigreturn` 调用 |
| 51 | `setpgid(pid, pgid)` | 新增：`pid = 0` 表示自己，`pgid = 0` 表示以 pid 为组号；只能设置自己或自己的子进程 |
| 52 | `tcsetpgrp(pgid)` | 新增：设置控制台的前台进程组 |

`procinfo`（44）返回的信息增加 `pgid`。

### 7.8 用户态改动

- **`sh`**：建进程组、切换前台进程组、忽略 `SIGINT`；前台任务被 `SIGKILL` / `SIGTERM` 终止时打印 `Killed` / `Terminated`（被 Ctrl-C 中断时内核已经回显了 `^C`，不再多说）；后台任务结束时按退出码显示 `Done`、`Interrupt`、`Killed`、`Terminated`、`Fault`（非法访问）或 `Exit N`。
- **`kill`**：`kill pid...` 仍然发送 `SIGKILL`；`kill -INT pid`、`kill -TERM pid`、`kill -2 pid` 等发送指定信号；`kill -TERM -4` 向进程组 4 发送。
- **`ps`**：增加 PGID 列。
- **`test_9`**：kill 后的退出码由 -1 改为 137。

### 7.9 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/proc/signal.c` | 发送、投递、`sigreturn`、处理方式设置、fork/exec 时的继承与重置、`setpgid` |
| `src/kernel/proc/type.h` | 信号常量、`proc_t` 新字段、`sigframe_t`、`procinfo_t.pgid` |
| `src/kernel/proc/proc.c` | 进程分配时初始化信号字段、fork 继承、`waitpid` 被信号打断；删除原来的 `proc_kill` / `proc_killed` |
| `src/kernel/proc/exec.c` | exec 成功后调用 `signal_exec` |
| `src/kernel/trap/trap_user.c` | 返回用户态之前调用 `signal_deliver`（替代原来的 `killed` 检查） |
| `src/kernel/lib/console.c` | 行模式下的 Ctrl-C、`fg_pgid`、`cons_set_fg` |
| `src/kernel/fs/pipe.c` `src/kernel/trap/timer.c` | 可中断等待的检查改为 `proc_signal_pending` |
| `src/kernel/syscall/*` `src/user/syscall_num.h` `src/user/help.h` `src/user/syscall.c` | 系统调用 46、49～52；用户库 `signal()` 与汇编桩代码 `__sigreturn` |
| `src/user/sh.c` `src/user/kill.c` `src/user/ps.c` | shell 的进程组与前台切换、`kill` 的信号参数、`ps` 的 PGID 列 |
| `src/user/test_11.c` | 信号测试 |

### 7.10 测试

**`test_11`**（`make run PROG=test_11`），实测全部通过（`all checks passed`）：

| 检查 | 验证的内容 |
| --- | --- |
| `signal()` 返回原来的处理方式 `SIG_DFL` | 设置接口 |
| 给自己发 `SIGUSR1`，处理函数运行一次、参数是 10，之后继续执行 | 投递与 sigreturn |
| 子进程每 0.1 秒给父进程发一次信号，父进程反复做一段只依赖寄存器的计算，结果与没有信号时相同（计算期间至少被打断 5 次） | 异步打断后现场完整恢复；处理函数故意大量使用寄存器 |
| 设为 `SIG_IGN` 后给自己发 `SIGUSR2`，进程继续运行 | 忽略 |
| 默认动作的 `SIGINT` 终止死循环的子进程，退出码 130 | 默认动作、128 + sig |
| `SIGKILL` 不能捕获、不能忽略；非法信号号被拒绝 | 参数检查 |
| 忽略了 `SIGINT`、`SIGTERM` 的子进程收到它们后仍然存活，`SIGKILL` 仍然能终止它（137） | `SIGKILL` 不可阻挡 |
| 处理函数里再给自己发同一个信号：它被屏蔽，处理函数返回后才投递（共运行 2 次，嵌套深度最大为 1） | 处理期间屏蔽 |
| 子进程在 `sleep(100)` 中收到信号：处理函数运行，`sleep` 在 5 秒内返回 | 打断 sleep |
| 子进程阻塞在空管道读上收到信号：处理函数运行，`read` 返回 0 | 打断管道读 |
| 两个子进程用 `setpgid` 放进同一个组，`procinfo` 显示组号；`kill(-pgid, SIGTERM)` 让两者都以 143 退出 | 进程组 |
| 对非子进程 `setpgid` 失败 | 权限检查 |
| 子进程不调用 `signal()`，收到信号时运行从父进程继承的处理函数 | fork 继承 |
| 子进程设置处理函数和 `SIG_IGN` 后 exec `/bin/sleep`：`SIGUSR2` 仍被忽略，`SIGUSR1` 按默认动作终止它（138） | exec 重置 |

调试中发现的一点：最初的测试在等待子进程时没有考虑 `waitpid` 会被发给自己的信号打断（返回 -1），读到了错误的退出码；改为被打断就重新等待之后通过。这正是 7.5 (d) 描述的行为。

**Ctrl-C 端到端**：用脚本通过管道向 QEMU 发送按键（`\x03` 即 Ctrl-C），实测：

| 操作 | 结果 |
| --- | --- |
| `sleep 300 &` 之后运行 `sleep 100`，2 秒后按 Ctrl-C | 回显 `^C`，立即回到提示符；`ps` 显示后台的 `sleep`（pid 3，PGID 3）仍在运行，`jobs` 显示 `[1]  Running   sleep 300` |
| `cat`，输入 `hello` 后按 Ctrl-C | `cat` 回显 `hello` 后被中断，回到提示符 |
| `cat \| wc`，输入 `abc` 后按 Ctrl-C | 两个进程都被中断（同一个进程组），回到提示符 |
| `vim /t.txt` 中按 Ctrl-C，再输入 `ihi`、Esc、`:wq` | vim 没有退出（原始模式下由 vim 自己处理），文件保存成功，`cat /t.txt` 输出 `hi` |
| `sleep 200 \| sleep 200 &` 之后 `ps` | 两个 `sleep`（pid 4、5）的 PGID 都是 4 |
| `kill -INT 3` | 提示 `[1]  Interrupt  sleep 300` |
| `kill -TERM -4` | `jobs` 提示 `[2]  Terminated sleep 200 \| sleep 200`，`ps` 中只剩 init、sh、ps |

**完整回归**：两种构建各跑一轮（每项先 `make clean`）：

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9、test_11 | 全部 `test sucess`，无 FAIL | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess` | 用例 2～6、16 共 6 个 FAIL（第 6 章所述 C 解析器不做的格式检查，预期结果） |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |


### 7.11 限制

- 没有作业控制：没有 `SIGSTOP` / `SIGCONT`、Ctrl-Z、`fg`、`bg`。进程组已经具备，作业控制还需要调度器支持「停止」状态、`waitpid` 支持报告停止的子进程。
- 没有 `sigprocmask`、`sigaction` 的完整语义（只有处理期间自动屏蔽同一信号），没有 `SA_RESTART`，也没有 `SIGCHLD`。
- 发给另一个核上正在用户态运行的进程的信号，要等它的下一次时钟中断（最多 0.1 秒）才投递，没有用 IPI 立即打断它。
- 原始模式下 Ctrl-C 不产生信号。一个让控制台处于原始模式、又不处理 Ctrl-C 的程序只能用 `kill` 结束（Astra 只有一个终端，要事先让它在后台运行）。
- 因非法访问被内核终止的进程退出码仍为 -1，没有改成 Linux 的 `SIGSEGV`（139）。

## 8 C 编译器 gcc：在 Astra 里编写、编译、运行 C 程序

### 8.1 目标

拓展二之后，Astra 已经有 shell 和 vim。但用户若想写一个新程序，只能回到宿主机交叉编译，再重新生成磁盘映像。
本拓展在 Astra 里提供一个自己编写的 C 编译器 `/bin/gcc`，这样完整的开发流程就能在 Astra 内部闭环：

```
/ $ vim hello.c
/ $ gcc hello.c -o hello
/ $ ./hello
hello, world!
```

设计上的几个决定：

- **一个可执行文件完成全部工作**。没有独立的 `cpp`、`cc1`、`as`、`ld`：`/bin/gcc` 依次做预处理、词法分析、语法分析、代码生成、汇编和 ELF 输出。它是一个普通的 Astra 用户程序。
- **整程序编译，没有链接器**。一次命令行给出组成程序的全部 `.c` / `.s` 文件，再加上 `/lib/crt0.s` 和 `/lib/libc.c`，所有汇编文本交给同一个汇编器，共用一张符号表。不支持 `-c`（分别编译后再链接）。
- **头文件和 C 库以源码形式放在磁盘上**：`/include/*.h`、`/lib/libc.c`、`/lib/crt0.s`。每次编译程序时都把 libc 一起编译。用户可以直接用 vim 阅读和修改它们。
- **语言范围**：C99 的整数子集。`char` 8 位（无符号，与 RISC-V 的约定一致），`short` 16 位，`int` 32 位，`long`、`long long` 和指针 64 位。支持结构体、联合、枚举、typedef、函数指针、可变参数、完整的预处理器等；不支持浮点（见 8.10）。
- **不移植 tcc 等现成编译器**，全部自行编写（参考资料见第 9 章）。

### 8.2 整体结构

```
 x.c ─┐                                         (每个 .c 文件一个编译单元)
      ├─ cpp.c 预处理 ─ lex.c 词法 ─ parse.c/type.c 语法与类型 ─ codegen.c 代码生成 ─┐
libc.c┘                                                                              │ 汇编文本(按函数/变量分块)
                                                                                     ▼
crt0.s、用户的 .s ───────────────────────────► main.c 可达性分析(去掉没用到的块) ─► asm.c 两遍汇编 ─► elf.c ─► a.out
```

| 文件 | 行数 | 内容 |
| --- | --- | --- |
| `src/user/gcc/main.c` | 324 | 驱动程序：命令行选项、调度各阶段、可达性分析、写出文件 |
| `src/user/gcc/lex.c` | 511 | 词法分析：token、字符串/字符常量与转义、整数常量的类型、错误信息（带源码行和 `^` 指示） |
| `src/user/gcc/cpp.c` | 937 | 预处理器：`#include`、对象宏/函数宏、`#` 与 `##`、可变参数宏、`#if` 表达式、条件编译、`__FILE__`/`__LINE__` |
| `src/user/gcc/parse.c` | 2591 | 递归下降语法分析，生成 AST；作用域、声明、初始化器、常量表达式求值 |
| `src/user/gcc/type.c` | 300 | 类型系统：整数提升、通常算术转换、给 AST 节点标注类型 |
| `src/user/gcc/codegen.c` | 956 | 由 AST 生成 RISC-V 汇编文本 |
| `src/user/gcc/asm.c` | 1475 | 两遍汇编器：RV64IM + Zicsr、伪指令、数据伪指令、数字局部标签 |
| `src/user/gcc/elf.c` | 134 | 写出 ELF 可执行文件（程序头、节头、符号表） |
| `src/user/gcc/util.c` `sys.c` `gcc.h` | 470 + 166 + 406 | 内存分配（arena）、字符串、Buf/Vec/HashMap；Astra 与宿主机两套系统接口 |
| `src/user/sysroot/lib/libc.c` | 1590 | C 标准库 |
| `src/user/sysroot/lib/crt0.s` | 31 | 程序入口 `_start`、`__syscall`、信号返回跳板 `__sigreturn` |
| `src/user/sysroot/include/` | 18 个文件，453 行 | `stdio.h` `stdlib.h` `string.h` `ctype.h` `stdarg.h` `stddef.h` `stdint.h` `stdbool.h` `limits.h` `assert.h` `errno.h` `unistd.h` `fcntl.h` `signal.h` `time.h` `sys/stat.h` `sys/wait.h` `astra.h` |

编译器本身只依赖很少的系统接口（读文件、写文件、`brk`、退出、时钟），集中在 `sys.c` 里。
同一份源码也能在宿主机上编译（`make gcc-host`，定义 `GCC_HOST`），开发时用它快速试验。两边编译同一个程序，得到的文件大小相同（例如 hello 都是 22032 字节）。

### 8.3 前端：预处理、词法与语法分析

- **词法**（`lex.c`）：先把文件切成"预处理 token"，预处理结束后才把数字转换成整数常量，并按 C 标准确定类型（`2147483648` 是 `long`，`0x80000000` 是 `unsigned int`）。
  没有结尾引号的 `'` 或 `"` 先作为单独的符号保留，只有在预处理之后仍然存在才报错。这样 `#if 0` 里写 `don't` 不会出错（与 GCC 一致）。
- **预处理**（`cpp.c`）：宏展开使用 Prosser 算法的 hideset（每个 token 记录"已经由哪些宏展开过"），以此保证 `#define SELF SELF + 1` 这样的自引用宏不会无限展开。
  `#if` 有自己的常量表达式求值器（支持 `defined`）。`#include <sys/stat.h>` 这样带目录的名字，在磁盘上对应 `/include/sys_stat.h`（Astra 的 `mkfs` 只支持一级子目录）。
  `gcc -E` 输出预处理结果：宏展开得到的 token 按宏调用所在的源码行归行。
- **语法与类型**（`parse.c`、`type.c`）：手写的递归下降分析器，生成带类型的 AST。
  `type.c` 负责整数提升和通常算术转换，例如 `unsigned char + unsigned char` 是 `int`，`-1 < 0u` 为假，`-1L < 0u` 为真。
  初始化器支持嵌套大括号、省略大括号、指定初始化器（`[3] = 7`、`.y = 2`）、字符串初始化字符数组、长度未知的数组（`int a[] = {...}`）以及柔性数组成员。
  全局变量的初始值在编译时求值，写成字节和重定位（`&arr[2]`、`"str"`、函数地址都是"某个符号 + 偏移"）；同一个对象内两个地址之差（`&a[5] - &a[0]`）也是常量。
- **错误信息**：给出 `文件:行:列`、源码行和 `^` 指示，例如：

```
/cctest/err_syntax.c:5:2: error: expected ',' or ';' before 'return'
     5 | 	return a;
       | 	^
```

  调用没有声明的函数是错误而不是警告（`implicit declaration of function 'printf' (missing #include?)`），因为按 C89 的隐式声明猜测参数类型，在 64 位下很容易得到错误的结果。

### 8.4 代码生成

`codegen.c` 采用**栈式代码生成**：表达式的结果总是放在 `a0`；二元运算先算一边并压栈，再算另一边，最后弹出到 `t1` 运算。
这种方法不做寄存器分配，生成的代码比优化编译器慢，但正确性容易保证，生成的汇编也容易对照源码阅读。`gcc -S` 的输出里每条语句前都有源码行的注释。

**值的表示**：寄存器里的值总是 64 位的"规范形式"：有符号类型符号扩展，无符号类型零扩展。
运算一律用 64 位指令完成，结果是 32 位类型时再规范化一次：`int` 用 `sext.w`，`unsigned int` 用左移 32 位再逻辑右移 32 位。
这样类型转换大多不需要指令：扩展到更宽的类型时值不变，只有截断到更窄的类型或改变符号时才需要规范化。

**栈帧**（`s0` 是帧指针，等于进入函数时的 `sp`）：

```
        s0 + 8*(i-8)   第 i 个参数 (i >= 8, 由调用者放在栈上)
  s0 ─► ──────────────
        s0-8 .. s0-64  可变参数函数: 序言把 a0~a7 存在这里, 正好与栈上的参数连成一片
        ra, 旧的 s0
        局部变量 ...
  sp ─►
```

- **调用约定**：前 8 个参数放在 `a0~a7`，其余参数按 RISC-V psABI 放在栈上；调用时保证 `sp` 16 字节对齐（代码生成器记录当前压栈的深度，必要时补 8 字节）。
- **可变参数**：`va_list` 就是指向"下一个参数"的 `char *`。`va_start` 由内建的 `__builtin_va_start()` 计算地址，`va_arg(ap, T)` 每次取 8 字节。因为寄存器参数被保存在栈参数的正下方，`printf` 的第 9 个以后的参数也能正确取到。
- **结构体**：赋值是逐字节复制。按值传递时，调用者先把实参复制到自己栈上的临时变量里，传递它的地址，被调用的函数在开头把它复制到同名的局部变量。
  返回结构体时，调用者准备接收返回值的临时变量，把它的地址作为隐藏的第 0 个参数传递。
  因为整个程序（包括 libc）都由同一个编译器编译，这里不必遵守 psABI 对结构体的规定，选用了最简单的方式。
- **分支**：条件分支指令只能跳 ±4KB，而一个长的函数体可能超过这个范围。因此条件跳转一律写成"条件分支越过一条无条件跳转"（`bnez a0, 1f; j .L.else.3; 1:`），无条件跳转 `j` 的范围是 ±1MB。
- **窥孔优化**：局部和全局的标量变量直接用 `lw a0, -20(s0)` 读写，不再先算地址；右操作数是 12 位以内的常数时使用立即数指令（`addi`、`andi`、`slli`、`slti`……）；右操作数是常数或标量变量时直接放进 `t1`，不经过栈。这一步使生成的程序再缩小约 15%（hello 从 26128 字节降到 22032 字节）。

### 8.5 汇编器与 ELF 输出

`asm.c` 是两遍汇编器：第一遍确定每个标签的地址，第二遍生成机器码。

- 指令：RV64I 与 M 扩展的全部指令、Zicsr 的 CSR 指令，以及常用伪指令（`li` `la` `call` `tail` `mv` `not` `neg` `seqz` `bgt` `ble` `j` `ret` 等）。
  `li` 按 64 位常数的值选择最短的指令序列（`lui`/`addi(w)`/`slli` 的递归分解，与 GNU as 的选择相同）。
- 伪指令：`.text` `.data` `.bss` `.rodata` `.section` `.globl` `.align` `.byte` `.half` `.word` `.dword` `.zero` `.string` `.equ` 等；`.file`/`.loc` 用来把错误信息对应回 C 源码行（例如 `err_link.c:6: error: undefined reference to 'helper'`）。
- 数字局部标签（`1:`、`1b`、`1f`），表达式支持 `%hi` / `%lo`。
- 布局：代码段从 `0x1000` 开始（可读可执行），只读数据紧接在代码之后；数据段从下一页开始（可读可写），bss 紧跟其后。
  最初把只读数据和代码混放在同一个节里，后面的指令就可能不再 4 字节对齐，第一个 hello 就因此在 Astra 上触发非法指令异常。现在只读数据单独收集，最后放在代码之后。
- `elf.c` 写出 ELF 头、程序头、节头和符号表（`riscv64-linux-gnu-objdump -d` 能显示函数名），可以通过拓展六中 Rust ELF 校验器的全部检查。

**与 GNU as 交叉验证**：`make gcc-asmcheck` 在宿主机上随机生成 400 条覆盖全部指令、伪指令、`li` 边界常数和数据伪指令的汇编程序，分别用 GNU as + ld 和 Astra gcc 汇编，然后逐字节比较代码段。实测：

```
asmcheck: identical (1908 bytes of .text, 477 source lines)
```

此外，全部测试程序和 libc 经 `gcc -S` 生成的汇编，也都能被 `riscv64-linux-gnu-as` 正常汇编。

### 8.6 去掉没有用到的代码

每次编译都要带上整个 libc（约 1600 行），如果全部放进可执行文件，即使是 hello 也有 91552 字节。
代码生成器因此把每个函数、每个全局变量都生成为一个独立的"块"，并记录它引用了哪些符号（调用、取地址、初始值里的重定位）。
驱动程序从 `main`、`_start` 和汇编文件里出现的符号出发做可达性分析，只把访问到的块交给汇编器，效果相当于链接器的 `--gc-sections`。
`gcc -v` 会报告保留了多少块，例如编译 hello 时是 `kept 35 of 317 functions and variables`。hello 因此从 91552 字节降到 26128 字节。

### 8.7 C 库

`/lib/libc.c` 只用编译器支持的 C 子集写成，宿主机上真正的 GCC 也能编译它（8.9 的对比测试依赖这一点）。

| 部分 | 内容 |
| --- | --- |
| 启动与退出 | `crt0.s` 的 `_start` 调用 `__libc_start_main(argc, argv)`，后者调用 `main` 再调用 `exit`；`exit` 依次运行 `atexit` 注册的函数、刷新所有输出缓冲 |
| 系统调用包装 | `read/write/open/close/lseek/dup/dup2/pipe/fork/execv/execvp/wait/waitpid/getpid/sleep/unlink/link/mkdir/chdir/getcwd/stat/fstat/kill/signal/raise`：参数顺序按 POSIX，在内部转换成 Astra 的约定（例如 Astra 的 `read` 是 `(fd, len, addr)`）；`open` 的 `O_TRUNC` 用"先删除再创建"实现，`O_APPEND` 用打开后移到末尾实现；`fork` 和 `execv` 之前先刷新输出缓冲，避免同一段输出被父子进程各输出一次 |
| 内存 | `malloc/free/calloc/realloc`：K&R《C 程序设计语言》8.7 节的空闲链表算法（首次适配、按地址排序、释放时合并相邻块），用 `brk` 扩展堆 |
| 输入输出 | 带缓冲的 `FILE`（标准输出行缓冲、标准错误不缓冲、文件全缓冲）；`fopen` 的 `r/w/a` 与 `+` 模式、`fgets/fputs/fread/fwrite/fseek/ftell/ungetc`；`printf` 系列支持 `-+ #0` 标志、宽度、精度、`*`、`hh/h/l/ll/z` 和 `d i u x X o c s p %`；`scanf` 系列支持 `d i u x o c s n` 和 `*` |
| 其他 | `string.h`、`ctype.h`、`strtol/strtoul/atoi`、`qsort`（快速排序，小区间插入排序）、`bsearch`、`rand/srand`（C 标准中的示例实现）、`assert`、`errno` 与 `strerror/perror` |

`astra.h` 提供 Astra 特有的接口：`uptime()`、`sleep_ticks()`、`consmode()`、`getdents()`，以及直接发起系统调用的 `__syscall(编号, ...)`。

### 8.8 磁盘布局与 mkfs 的改动

```
/
├── bin/     sh ls cat vim ... gcc
├── test/    test_1 ~ test_14
├── include/ stdio.h stdlib.h ... sys_stat.h sys_wait.h astra.h
├── lib/     crt0.s libc.c
├── demo/    hello.c sort.c files.c pipe.c signal.c calc.c life.c wordfreq.c bench.c  以及它们的参照版本 *.ref
├── cctest/  编译器测试用例 (c_*.c、err_*.c、multi_*.c、asm_*.s、check.h)
└── dev/     stdin stdout stderr zero null gpt0   (内核启动时创建)
```

- `mkfs` 原来只使用 10 个直接映射块，单个文件不能超过 40KB；而 `gcc` 本身（约 100KB）和 `libc.c` 都超过这个限制。在 Astra 上第一次运行 gcc 时，内核拒绝执行它：`exec /bin/gcc: rejected: segment data outside the file`（文件被截断了，拓展六的 ELF 校验拦下了它）。
  现在 `mkfs` 按照与内核 `inode.c` 相同的布局支持一级间接映射，单个文件最大 8MB。
- `mkfs` 原来会去掉文件的扩展名，现在只去掉 `.elf`，所以 `.c`、`.h`、`.s` 文件保留原名；节点数上限从 128 提高到 256。

### 8.9 测试

**test_12：汇编器**（前一阶段完成）。汇编 `/cctest/asm_*.s` 并运行，覆盖函数调用、递归、乘除法、各种数据宽度、`.equ`、64 位 `li`；另外验证向只读段写入时进程被内核终止，以及汇编错误时报告行号且不生成输出文件。

**test_13：C 语言**。在 Astra 里用 `/bin/gcc` 编译 `/cctest` 下的自检程序并运行。每个程序用 `CHECK(表达式, 预期值)` 逐项比较，预期值事先在宿主机上用原生 GCC（`-funsigned-char`，同为 LP64）运行同一份源码验证过：

| 程序 | 检查项 | 内容 |
| --- | --- | --- |
| `c_arith.c` | 104 | 运算优先级、各宽度与符号的运算、整数提升、溢出回绕、32 位截断、常量的类型、复合赋值、自增自减 |
| `c_ptr.c` | 46 | 指针算术、指针差、多维数组、数组指针、指针的指针、字符串、小端字节序、空指针 |
| `c_struct.c` | 65 | 成员布局与对齐、`offsetof`、结构体赋值、嵌套、联合、枚举、链表、匿名成员、柔性数组、按值传递与返回、复合字面量 |
| `c_control.c` | 27 | 各种循环、`break/continue`、`switch`（贯穿、`default`、`case` 范围、`char` 和 `long` 的 `case`）、`goto`、短路求值、超过 4KB 的函数体 |
| `c_func.c` | 25 | 递归、超过 8 个参数（含有局部变量的情况）、函数指针表、回调、`qsort`、可变参数（含超过 8 个的）、`static` 局部变量、返回各种宽度、相互递归 |
| `c_pp.c` | 24 | 对象宏/函数宏、`#` `##`、可变参数宏、嵌套展开、自引用宏、条件编译、`#if` 算术、`__LINE__`、字符串拼接 |
| `c_init.c` | 50 | 全局/局部的标量、数组、结构体初始化，指定初始化器，全局指针的重定位，地址差常量，省略大括号，`static` 局部变量 |
| `c_misc.c` | 30 | `const/volatile`、`sizeof` 的各种形式、`stdint.h`/`stdbool.h`、深层表达式、函数指针与整数的转换、转义字符 |
| `c_libc.c` | 73 | `printf` 各种格式、字符串函数、`strtok`、`ctype`、`strtol`、`sscanf`、`malloc/realloc/free`、`rand` |
| `multi_a.c` + `multi_b.c` | 6 | 两个源文件组成一个程序：`extern` 变量、跨文件调用、两个文件里同名的 `static` 函数和变量互不影响 |

另外有 5 个编译错误用例（未声明的变量、缺少分号、隐式声明函数、未定义的函数、浮点数），要求错误信息带有正确的文件名、行号（和列号），退出码为 1，并且不生成输出文件。还检查了 `gcc -S` 和 `gcc -E`。
QEMU 中的实测结果：10 个程序全部输出 `PASS`（共 450 项检查），5 个错误用例和 `-S`、`-E` 检查全部通过，最后输出 `all checks passed`。

开发中这些测试发现并修复了以下问题：

- 长度未知的数组被当成长度 0（`struct pt a[] = {{1, 1}, {2, 2}}` 报错）；
- 多余的初始值只跳过了第一个元素；
- 全局初始化中的地址差不被当作常量；
- `#if 0` 里的单引号报错；
- 链接错误报告的是生成的汇编的行号；
- 超过 8 个参数并且有局部变量的函数，第 9 个以后参数的偏移算错（局部变量在链表中排在形参前面）。

**test_14：与真正的 GCC 对比**。`/demo` 下的每个示例程序都由 `Makefile` 在宿主机上用 `riscv64-linux-gnu-gcc -O1` 编译一份参照版本 `/demo/<名字>.ref`，使用同样的 `libc.c`、`crt0.s` 和头文件。
test_14 在 Astra 里用 `/bin/gcc` 编译同一份源码，用相同的参数和标准输入运行两个版本，要求退出码和全部输出完全相同（`bench` 输出的耗时除外）。QEMU 中的实测结果：

| 示例 | 内容 | Astra gcc 大小 | GCC -O1 大小 | 输出 |
| --- | --- | --- | --- | --- |
| `hello.c` | 输出参数 | 22032 | 17288 | 相同 |
| `sort.c` | 快速排序（libc）、链表归并排序、堆排序，3000 个随机数，统计比较次数 | 39216 | 17288 | 相同 |
| `files.c` | `fopen/fprintf/fgets`、追加写、`fseek/ftell`、统计行/词/字符、`remove` | 39376 | 17288 | 相同 |
| `pipe.c` | 两个子进程用两条管道组成"产生 → 筛选素数"的流水线，`waitpid` 取退出码 | 30672 | 17288 | 相同 |
| `signal.c` | 处理函数、`raise`、子进程忽略 `SIGINT` 后被 `SIGKILL` 终止（退出码 137） | 26568 | 17288 | 相同 |
| `calc.c` | 递归下降的整数计算器，从标准输入读表达式，支持变量和错误提示 | 30976 | 17288 | 相同 |
| `life.c` | 生命游戏 12 代 | 30640 | 17288 | 相同 |
| `wordfreq.c` | 哈希表统计单词频率并排序 | 43712 | 17288 | 相同 |
| `bench.c` | 计算密集型基准（规模 20） | 39304 | 17288 | 相同（耗时除外） |

参照版本的大小都是 17288 字节，因为 GCC 的输出以页对齐，文件大小不随代码多少变化。
`bench` 的总耗时：Astra gcc 编译的版本 20 个时钟滴答（2 秒），GCC -O1 的版本 2 个滴答。其中 Astra 版本的各项为：斐波那契 1、素数筛 4、矩阵乘法 12、字符串处理 3。
对于计算密集的代码，栈式代码生成大约比 GCC -O1 慢一个数量级，矩阵乘法这类数组下标运算多的代码差距最大。其余示例主要花时间在系统调用上，两个版本的耗时都在 1 个滴答以内（`signal.c` 两者都是 10 个滴答，来自程序里的 `sleep(1)`）。

**编译耗时**：在 QEMU 中运行 `gcc -v /demo/hello.c -o hello`，实测输出如下（gcc 的提示信息写到标准错误，sh 会在前面加上 `ERROR:`）：

```
gcc: /demo/hello.c: preprocess 4 ms, parse 3 ms, codegen 1 ms
gcc: /lib/libc.c: preprocess 23 ms, parse 36 ms, codegen 26 ms
gcc: kept 35 of 317 functions and variables (the rest are unused)
gcc: assemble 3 file(s): text 14211 bytes, data 96 bytes, bss 1300 bytes (21 ms)
gcc: wrote hello (22032 bytes)
```

一次编译大约 0.1 秒，大部分时间花在每次都要重新编译的 libc 上。编译 `calc.c` 时保留了 344 块中的 66 块，生成的文件为 30976 字节。`/bin/gcc` 本身是 100256 字节。

**完整回归**：两种构建各跑一轮，每一项之前都先 `make clean`。`test_1`、`test_4` 通过管道提供键盘输入。

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9、test_11 ~ test_14 | 全部 `test sucess`，无 FAIL（test_5 ~ test_9、test_11 ~ test_14 都输出 `all checks passed`） | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess` | 6 个 FAIL（第 6 章所述 C 解析器不做的格式检查，预期结果） |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |

### 8.10 限制

- 不支持浮点数（`float`、`double` 以及浮点常量会报错），也没有位域、变长数组、`long double`、内联汇编。
- 整程序编译：不支持 `-c` 和分别编译后的链接，也不能链接宿主机编译的目标文件。
- 结构体的按值传递与返回使用自己的约定，与 psABI 不兼容（Astra 里的程序都由同一个编译器编译，因此不受影响）。
- 不做寄存器分配等优化，计算密集的代码大约比 GCC -O1 慢一个数量级。
- 没有调试信息（`-g` 被忽略）。
- `-O`、`-W`、`-g`、`-std=` 等选项被接受但不起作用，方便直接套用习惯的命令行。

---

## 9 引用说明

- 管道的环形缓冲区与睡眠/唤醒的整体思路与 MIT xv6 的 pipe 相似；本实现自行编写，在字节计数、与 `file_t` 的集成和关闭语义上有所不同。
- COW 使用 PTE 保留位做标记是通用做法。
- MLFQ 的规则（多级队列、用完时间片降级、睡眠保持级别、周期性提升）来自经典教材 Remzi H. Arpaci-Dusseau 等《Operating Systems: Three Easy Pieces》第 8 章的思想；代码为本项目自行编写，唤醒放队头、IPI 抢占、`wfi` 空闲等是本项目的设计。
- 终端控制使用标准 ANSI/VT100 转义序列。
- 信号机制（发送/投递分离、在用户栈上保存现场、`sigreturn`、进程组与终端前台进程组、`128 + 信号号` 的退出码惯例）沿用 Unix/POSIX 的设计，参考了 xv6 的 kill 实现思路与 Linux 的公开文档（`signal(7)`、`setpgid(2)`、`tcsetpgrp(3)`）；代码为本项目自行编写。
- ELF 文件格式与各字段含义依据 System V ABI 的 ELF 规范与 RISC-V ELF psABI（`EM_RISCV = 243`）；校验逻辑为本项目自行设计编写。
- Rust 与 C 混合链接的方式（`no_std` 静态库、`extern "C"`、`#[panic_handler]`）是 Rust 嵌入式/裸机开发的通用做法，参考 Rust 官方文档《The Embedonomicon》与 `core` 库文档；代码为本项目自行编写。
- C 编译器（第 8 章）的整体结构（预处理 token 与 hideset 宏展开、递归下降分析、栈式代码生成、用 `Initializer` 树处理初始化器）参考了 Rui Ueyama 的 chibicc（MIT License）的设计思路，宏展开算法出自 Dave Prosser 的 C 预处理器算法；指令编码依据《The RISC-V Instruction Set Manual》，调用约定、寄存器名与 `li` 的分解方式依据 RISC-V ELF psABI 与 GNU as 的行为（用 `make gcc-asmcheck` 逐字节对照）；`malloc` 的空闲链表算法来自 Kernighan 与 Ritchie《The C Programming Language》第 8.7 节，`rand` 使用 C 标准中给出的示例实现，词频统计示例中的 FNV-1a 是公开的哈希算法。编译器、汇编器、C 库与测试代码均为本项目自行编写，没有复制上述来源的代码。
- 其余内容为本项目原创。
