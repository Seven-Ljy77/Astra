> [← 上一章](11-job-control.md) · [文档索引](../README.md) · [下一章 →](13-fs-semantics.md)

# 12 线程

## 12.1 原来的状况与问题

Astra 的 `proc_t` 同时承担两种角色：

- **资源的容器**：页表、堆、栈、mmap 区域、打开文件表、工作目录、信号处理方式；
- **执行流**：内核栈、`ctx`、trapframe、调度状态、睡眠位置。

一个进程只能有一个执行流。想在两个核上同时计算，只能 fork 出两个进程，再用管道交换数据。fork 出的进程地址空间是独立的（写时复制），不能直接共享一个数组或一个计数器。

做线程，就是把这两种角色拆开：同一进程的多个线程共用资源，各自有执行流。拆开之后会出现几个单线程时不存在的问题：

| 问题 | 单线程时为什么没有 |
| --- | --- |
| 两个线程同时缺页、`brk`、`mmap` | 一个地址空间只有一个执行流在改它 |
| 一个线程 `munmap` 后，另一个核上的线程还在用 TLB 里的旧映射 | 返回用户态时会刷新整个 TLB，而一个地址空间同一时刻只在一个核上运行 |
| 线程之间的同步：锁、等待某个条件 | 进程之间只能通过管道，内核替它们同步 |
| exit、信号、Ctrl-Z 作用于"进程"还是"线程" | 两者是同一个东西 |

## 12.2 拆分进程结构

采用 Linux 的做法：`proc_t` 仍然是调度的单位（也就是线程），共享的资源抽成带引用计数的对象，同一进程的线程指向同一个对象。

| 对象 | 内容 | 位置 |
| --- | --- | --- |
| `mm_t` | 页表、堆顶、主线程栈的页数、mmap 链表、trapframe 槽位的占用位图；`lk` 保护地址空间的修改 | `mem/type.h`、`mem/mm.c` |
| `files_t` | 打开文件表、工作目录；`lk` 保护 fd 的分配、`close`、`dup2`、`chdir` | `proc/type.h`、`proc/proc.c` |
| 线程组 | 组长（主线程）、还活着的线程数 `nlive`、是否正在退出 `group_exiting` | 记在组长的 `proc_t` 上，由组长的 `lk` 保护 |

```
        进程 (线程组)                          proc_t: 每个线程一个
   ┌──────────────────────┐        ┌──────────┬──────────┬──────────┐
   │ mm_t     (ref = 3)   │◀───────│ 主线程   │ 线程 B   │ 线程 C   │
   │ files_t  (ref = 3)   │◀───────│ pid = 7  │ pid = 9  │ pid = 10 │
   └──────────────────────┘        │ leader=7 │ leader=7 │ leader=7 │
                                   │ tf 槽位0 │ tf 槽位1 │ tf 槽位2 │
                                   └──────────┴──────────┴──────────┘
```

- `fork`：子进程新建 `mm_t`（写时复制父进程的页表）和 `files_t`（复制父进程的表）。
- `clone`：新线程与调用者共用 `mm_t`、`files_t`，引用数加 1。
- `exec`：新建 `mm_t`，换掉旧的；旧的引用数减 1。
- 线程离开：引用数减 1，最后一个使用者销毁页表、关闭文件。

这一步（提交 80deef6）只改结构，不改行为：每个进程仍然只有一个线程。改完先跑了一轮完整回归，`test_1` ~ `test_17` 全部通过，然后才开始加线程。

**进程号与线程号**：每个线程的 `pid` 字段是它的线程号（`gettid`）；进程号（`getpid`）是组长的 `pid`，所以主线程的线程号等于进程号。`ps` 显示每个线程一行，`procinfo` 新增 `tgid`（所属进程号，使用原来的填充字段，结构大小不变）。

## 12.3 trapframe 槽位

进入内核时，trampoline 通过 `sscratch` 找到当前线程的 trapframe，并且在切换页表之前就要把寄存器存进去，所以 trapframe 必须映射在用户页表里。原来它在固定地址 `TRAPFRAME`；多个线程共用一张页表时，这个地址只能放一个线程的 trapframe。

解决办法是在 `TRAPFRAME` 下面预留 `MAX_THREADS = 16` 页作为槽位：

```
VA_MAX ─┬─ trampoline            (所有进程共用)
        ├─ TRAPFRAME_AT(0)       主线程的 trapframe (就是原来的 TRAPFRAME)
        ├─ TRAPFRAME_AT(1)       线程的 trapframe
        │   ...
        ├─ TRAPFRAME_AT(15)
USTACK_TOP ─ 主线程用户栈 (向下增长)
        ...
MMAP_END ── mmap 区域 (线程栈由用户库在这里分配)
```

- 创建线程时 `mm_map_tf` 找一个空闲槽位，把新线程的 trapframe 页映射上去，地址记在 `proc_t.tf_va`。
- `trap_user_return` 把 `tf_va` 传给 `user_return`，后者写进 `sscratch`。trampoline 的汇编代码一行没改。
- 用户栈顶从 `TRAPFRAME` 下移到 `USTACK_TOP`（下移 15 页）。用户程序看到的地址空间布局只有这一点变化：用户库里的 `MMAP_END` 不变，栈仍然从高地址向下增长。

## 12.4 创建、退出与回收

### 系统调用

| 编号 | 名称 | 作用 |
| --- | --- | --- |
| 56 | `clone(entry, arg, stack)` | 创建线程：共用地址空间和文件表，从 `entry` 开始在 `stack` 上运行，`a0 = arg`；返回线程号 |
| 57 | `thread_exit(code)` | 只结束调用者；如果它是最后一个线程，整个进程以 `code` 退出 |
| 58 | `thread_join(tid, &code)` | 等待同一进程的线程结束，取得退出码并回收它 |
| 59 | `gettid()` | 当前线程号 |
| 60 | `futex(addr, op, val)` | 见 12.7 节 |

`clone` 复制调用者的整个 trapframe 再改 `epc`、`sp`、`a0`，所以 `gp` 等寄存器与调用者一致。新线程的 `ra` 没有意义：用户库的启动桩 `thread_start` 调用用户函数，返回后调用 `thread_exit`，不会从桩函数返回。

### 退出

| 情况 | 结果 |
| --- | --- |
| 某个线程调用 `exit(n)`，或者收到致命信号、非法访问 | 整个进程退出：第一个这样做的线程决定退出码，组里其他线程收到 `SIGKILL` |
| 线程调用 `thread_exit`，组里还有别的线程 | 只有它成为僵尸，退出码留给 `thread_join` |
| 最后一个线程离开 | 进程结束：子进程过继给 proczero，叫醒父进程；父进程在 `waitpid` 中回收组长和组里剩下的僵尸线程 |

主线程也可以先 `thread_exit`，进程在最后一个线程离开时结束，退出码是那个线程的。没有被 join 的线程结束后一直是僵尸，进程结束时统一回收。

非组长线程的 `parent` 为 `NULL`，父子关系只记在组长上。`waitpid` 遍历 `parent == 自己的组长` 的进程，线程自然被跳过；`fork` 出的子进程的父亲也是调用者的组长，所以子进程属于整个进程，而不是某个线程。

**组长成为僵尸，不等于进程结束**：`waitpid` 回收一个僵尸组长之前，要确认 `nlive == 0`，并且组里没有还在运行的线程。最后一个线程把 `nlive` 减到 0 以后，还要拿到父进程的锁才把自己设成僵尸，这两步之间父进程可能正好在检查。

### 加锁顺序

线程组引入了新的加锁组合，统一规定为：**父进程 → 组长 → 组内其他线程**。

- `thread_join`：所有 join 操作都在组长的锁下进行，睡在 `&leader->nlive` 上。如果每个线程锁自己再锁目标，两个线程互相 join 时会以相反的顺序加锁而死锁；统一用组长的锁就没有这个问题。
- 线程离开（不是最后一个）：在组长的锁下把 `nlive` 减 1、把自己设成僵尸、叫醒 join 的线程，三步在同一段临界区里完成。
- `clone` 与 `exit` 的竞争：`exit` 扫描组里的线程发 `SIGKILL` 时，新线程可能刚创建、还没被扫到。`clone` 在新线程可以运行之后，在组长的锁下再检查一次 `group_exiting`。两者都在组长的锁下读写这个标记：要么 `clone` 看到它、自己杀掉新线程，要么 `exit` 的扫描看到新线程。

## 12.5 共享地址空间的并发

`mm_t.lk` 保护地址空间的所有修改：

- 缺页处理（懒分配、栈增长、打破写时复制）：`uvm_fault` 加锁后调用 `uvm_fault_locked`；
- `brk`、`mmap`、`munmap`；
- `fork` 复制页表（复制会把父进程可写的页面改成写时复制）。

**内核代替用户读写内存（`uvm_copyin/copyout`）**：原来先查页表得到物理地址，再拷贝。现在另一个线程可能在两步之间 `munmap` 这一页，把物理页还给空闲链表，内核就会写到已经释放、甚至已经分给别人的页面上。

解决办法是"钉住"页面：在地址空间的锁内查页表，把物理页的引用数加 1；拷贝完以后再减 1。即使页面在拷贝期间被撤销映射，它也要等引用数降到 0 才真正释放。引用数本来就有，写时复制用它记录共享者，这里复用。这样拷贝不需要一直持有地址空间的锁。

**多余的缺页**：线程 A 和 B 在两个核上同时写同一个写时复制页面。A 先拿到锁、复制了页面、把 PTE 改成可写；B 的 TLB 里还是只读的旧项，写入时同样缺页。B 拿到锁后发现 PTE 已经可写、不是写时复制页。原来这种情况返回"非法访问"，进程会被杀死。现在的处理是：页表已经允许这次访问，就刷新本核的 TLB 并返回成功，让 B 重新执行这条指令。

## 12.6 TLB 一致性

单线程时，一个地址空间同一时刻只在一个核上运行，而且每次进出用户态都会写 `satp` 并刷新整个 TLB，所以内核修改页表后只需刷新本核。多线程时，另一个核上同一进程的线程可能正在用户态运行，它的 TLB 里还缓存着旧的映射。

需要刷新其他核的情况，都是**收紧或撤销**映射：

| 操作 | 不刷新其他核的后果 |
| --- | --- |
| `munmap`、`brk` 收缩：撤销映射并释放页面 | 另一个核上的线程继续读写已经释放的页面 |
| 打破写时复制：换成新的物理页，放弃对旧页的引用 | 另一个核上的线程继续读旧页，看不到新的写入；旧页可能被释放 |
| `fork`：父进程可写的页面改成只读的写时复制页 | 父进程另一个线程的写入不触发复制，子进程会看到 |

放宽权限（懒分配、写时复制页只剩自己一个使用者时直接改成可写）不需要刷新：旧的 TLB 项最多引起一次 12.5 节的多余缺页。

`mm_tlb_shootdown` 先用 `sfence.vma` 刷新本核；如果地址空间被多个线程共用（`ref > 1`），再通过 SBI 的 RFENCE 扩展（`sbi_remote_sfence_vma`）请 OpenSBI 让其他核执行 `sfence.vma`。OpenSBI 等其他核完成后才返回。顺序很重要：**先撤销映射，再刷新其他核，最后才释放页面**。`munmap` 和 `brk` 收缩改用 `unmap_user`：每撤销 32 页刷新一次，然后释放这 32 页。

### 对照实验

`make ... NO_SHOOTDOWN=1` 构建时不刷新其他核（本核仍然刷新）。`test_18` 第 7 项检查这件事：

1. 子进程 `mmap` 一页，线程 W 在另一个核上不停往里写递增的计数；
2. 主线程 `munmap` 这一页，立即再 `mmap` 两页并把第一页清零。刚释放的物理页最先被重新分配，所以新映射很可能拿到同一个物理页；新映射要两页，放不进刚空出的一页，虚拟地址一定不同；
3. 主线程空转一会儿后检查新页面：如果它不再是 0，就只能是 W 通过旧的 TLB 项写进来的，以状态 2 退出。

正常构建时，W 在 `munmap` 之后立即缺页，整个进程以 -1 结束（"process 38 killed"），这一项通过。`NO_SHOOTDOWN=1` 下连续运行 3 次的结果：

| 次数 | 结果 |
| --- | --- |
| 1 | 通过（W 碰巧先被时钟中断打断，返回用户态时 TLB 已经刷新） |
| 2 | 内核 panic：`Load page fault`，`stval = 0x3c63569`，位置在 `pmem_try_alloc`（`pmem.c:97`） |
| 3 | 这一项失败：进程以状态 2 结束 |

第 2 次最能说明问题：页面释放后，空闲链表的"下一个"指针就存在页面的前 8 个字节里。W 通过旧的 TLB 项把计数（0x3c63569）写进了这里，内核下一次分配页面时顺着这个"指针"去读，触发了内核态缺页。一个用户程序的普通写入破坏了内核的空闲链表。

## 12.7 futex 与用户态同步

线程之间需要锁。只用自旋锁会让等待者白白占着 CPU；每次加锁都进内核又太慢。futex（Fast Userspace muTEX）的做法是：锁就是用户内存里的一个整数，没有竞争时只用原子指令操作它；只有需要等待时才进内核睡眠。

`futex(addr, FUTEX_WAIT, val)`：如果 `*addr == val` 就睡眠，否则立即返回 -1。`futex(addr, FUTEX_WAKE, n)`：叫醒最多 n 个在 `addr` 上等待的线程。关键在于"检查值"和"睡眠"之间不能漏掉唤醒：两者都在 `futex_lk` 下进行，`FUTEX_WAKE` 也要先拿这把锁，所以唤醒要么发生在检查之前（值已经变了，不睡），要么发生在睡下之后（能找到并叫醒它）。

等待者的标识是（地址空间，用户虚拟地址），记在 `proc_t.futex_addr`。实现很简单：一把全局锁，唤醒时扫描进程表。

用户库（`src/user/lib/thread.c`）在它之上实现：

- **互斥锁** `mutex_t`（Drepper 的 mutex2）：值 0 表示没有上锁，1 表示上锁，2 表示上锁且可能有人在等。没有竞争时加锁、解锁各一条原子指令；只有值为 2 时，解锁才调用 `futex` 唤醒一个等待者。
- **条件变量** `cond_t`：一个计数器 `seq`。等待者记下 `seq`，释放锁后在 `seq` 上 `FUTEX_WAIT`；如果在释放锁和睡下之间有人 signal，`seq` 已经变了，`FUTEX_WAIT` 立即返回，不会漏掉唤醒。
- **`thread_create / thread_join`**：用 `mmap` 分配 64KB 的线程栈（懒分配），把用户函数和参数放在栈顶；`join` 之后由 join 的一方 `munmap` 这个栈，因为线程不能释放自己正在用的栈。

## 12.8 信号、作业控制、文件描述符、fork 与 exec

| 情况 | 行为 |
| --- | --- |
| `kill(pid)`、进程组信号、Ctrl-C/Ctrl-Z | 由进程中的一个线程处理：组长；组长已经退出时，是组里任意一个活着的线程。进程组信号每个进程只发一次 |
| 致命信号的默认动作 | 处理它的线程调用 `proc_exit`，整个进程退出 |
| 停止信号的默认动作 | 处理它的线程把同一个信号转发给组里其他线程（带 `group_stop` 标记，收到的线程不再转发），整个进程停止；shell 通过组长得知停止 |
| `SIGCONT` | 进程的所有线程都继续 |
| `signal()` 设置处理方式、`setpgid` | 属于整个进程：组里每个线程都改 |
| 信号屏蔽字、待处理的信号 | 每个线程各自一份 |
| `fork` | 子进程只有调用者这一个线程（与 POSIX 一致） |
| `exec` | 只允许主线程调用；先结束其他线程，再加载新程序 |

### 文件描述符被另一个线程关闭

单线程时，系统调用通过 fd 取到 `file_t` 指针后可以一直用到返回，因为只有它自己能 `close`。多线程时，线程 A 阻塞在 `read(fd)` 上，线程 B 可以 `close(fd)`：如果这是最后一个引用，`file_t`（以及管道、inode）会被释放，A 醒来后使用的是已经释放的对象。

做法与 Linux 相同：`arg_fd` 在文件表的锁内取出 `file_t` 并加一个引用，记在 `proc_t.sys_file` 上；系统调用返回后由 `syscall()` 统一放开。`close` 只是把 fd 从表里拿掉，阻塞在 `read` 上的线程照常完成，最后一个引用在它返回时才放开。每个系统调用最多调用一次 `arg_fd`，所以当时 9 个用到 fd 的系统调用都不需要修改。

放开时有一个细节：最后一次释放可能要释放 inode、写磁盘，必须在文件系统操作（`begin_op`）之内。`read`、`write` 等不在文件系统操作里，所以放开时先用 `file_put_if_shared` 尝试：引用数大于 1 就直接减 1（通常情况，不需要开启事务）；只有它是最后一个引用时，才在 `begin_op/end_op` 之内调用 `file_close`。

系统调用自己修改 fd 表时也要考虑别的线程：fd 一放进表里就可能被关闭。`dup` 因此先增加引用计数再分配 fd；`pipe` 在返回用户态之前额外持有两端的引用，失败回滚时只清理仍指向本次管道的 fd（两处原来的写法可以让内核 panic，见 [design.md 第 2.1 节](../design.md#21-代码审查与优化)）。`fork` 复制页表和复制内存记录（堆顶、栈页数、mmap 链表）在同一次持有地址空间锁期间完成，子进程拿到的是同一时刻的地址空间。

`exec` 结束其他线程（`thread_exec_prepare`）放在系统调用分发处、文件系统操作（`begin_op`）**之前**。如果放在 `proc_exec` 里，会形成死锁：`exec` 已经在一个文件系统操作中，被杀的线程可能正在 `begin_op` 里等日志提交，而提交要等所有进行中的操作（包括 `exec` 的）结束。等待期间置位 `group_exiting`：被杀的线程走 `proc_exit` 时不会把自己的退出当成整个进程的退出。

## 12.9 测试

`make run PROG=test_18` 的实际输出（其中 3 行数字每次不同，见下面的表）：

```
[ ok ] 4 threads return their results through join
[ ok ] threads share globals, getpid is the same, gettid differs
[ ok ] main thread's tid is the pid
[ ok ] procinfo shows the thread with tgid = pid
[ ok ] joining a reaped thread or the main thread fails
[ ok ] exit in one thread ends the whole process (status 42)
[ ok ] all threads of the exited process are freed
[ ok ] process ends when its last thread exits, with that thread's code
[ ok ] unjoined threads are freed with the process
[ ok ] SIGKILL to the process ends all its threads
[ ok ] futex_wait returns at once when the value differs
[ ok ] futex_wake with no waiters wakes 0
[ ok ] 4 threads x 20000 increments under a mutex: no update lost
       without a mutex: 1105791 of 4000000 increments survived
[ ok ] bounded buffer with condition variables: 2 producers, 2 consumers, sums match
[ ok ] concurrent lazy-allocation faults on the same 512 pages keep both threads' data

unexpected exception: Store/AMO page fault
trap_id = 0x000000000000000f, sepc = 0x00000000000010a2, stval = 0x0000003ffaffe000
process 38 killed
[ ok ] after munmap the other thread faults instead of writing the freed page
       (the process ended with status -1)
       one thread: 30 ticks, two threads: 14 ticks
[ ok ] two threads finish the same work faster than one
[ ok ] SIGSTOP stops all 3 threads of the process
[ ok ] SIGCONT continues all of them
exec from a multithreaded process
[ ok ] fork copies only the calling thread; exec ends the other threads
       close returned 0, write returned 2, the blocked read returned 2
[ ok ] closing an fd another thread is reading from: the read still completes
all checks passed
```

中间 3 行内核输出是第 7 项预期的结果：`munmap` 之后写入的线程缺页，整个进程被终止。

第 11 项：子进程的一个线程阻塞在管道读端的 `read` 上，主线程 `close` 读端，紧接着新建两个管道（复用刚空出的文件表项），再往原管道写入 `"hi"`，然后关闭写端。正常情况下读线程读到这 2 个字节。作为对照，临时去掉 `arg_fd` 中加引用的那一行重新运行：`close` 时读端就被真正关闭，写入失败，关闭写端后管道两端都已关闭，管道所在的页面被释放，而读线程仍睡在这个管道上。实际结果是测试卡住、200 秒后超时。卡住的具体原因推测是释放的页面被紧接着新建的管道重新使用，读线程醒来后看到的是"新管道"的状态而继续等待（没有进一步验证）。

第 12~14 项是之后的审查中增加的，让一个线程与另一个线程的系统调用反复竞争，接在上面的输出之后：

```
[ ok ] failing pipe() racing with close: no double free, no leak
[ ok ] dup() racing with close of both fds: no use after free
       0 of 300 forks saw a stale page
[ ok ] fork during mmap/munmap in another thread gets a consistent address space
```

它们在修正前的内核上分别是 `panic! file_close: ref underflow`、`panic! file_dup: ref is zero` 和 `87 of 300 forks saw a stale page`。竞争类测试依赖调度时机，通过不能证明没有竞争，只能说明原来稳定出现的问题没有再出现。

上面 3 项之外的内容连续运行 5 次全部通过，其中每次变化的数字：

| 次数 | 不加锁时保留下来的计数（共 4,000,000 次） | 一个线程 | 两个线程 |
| --- | --- | --- | --- |
| 1 | 2,250,223 | 28 滴答 | 15 滴答 |
| 2 | 1,875,289 | 28 滴答 | 14 滴答 |
| 3 | 2,283,712 | 28 滴答 | 14 滴答 |
| 4 | 2,122,168 | 28 滴答 | 14 滴答 |
| 5 | 1,105,791 | 30 滴答 | 14 滴答 |

- **不加锁的计数**：4 个线程各做 1,000,000 次 `count = count + 1`。读、加、写不是原子的，两个核同时做会互相覆盖，每次丢失 40%~70% 的更新；加了互斥锁的 4 × 20,000 次一次也没有丢。这一项只打印数字、不做检查（丢失多少取决于调度）。
- **并行加速**：同样的计算（40 亿次乘加）一个线程做 28~30 个滴答，两个线程各做一半 14~15 个滴答，约为一半。QEMU 的两个核由宿主机的两个线程模拟，是真正的并行。

## 12.10 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/mem/mm.c` | `mm_t` 的分配、引用计数、trapframe 槽位、`mm_tlb_shootdown` |
| `src/kernel/mem/uvm.c` | 缺页加锁、多余的缺页、钉住页面的 `copyin/copyout`、`unmap_user`、`mmap/munmap` 加锁、打破写时复制后刷新 |
| `src/kernel/mem/type.h` | `mm_t`、`TRAPFRAME_AT`、`USTACK_TOP`、`MAX_THREADS` |
| `src/kernel/proc/thread.c` | `proc_clone`、`thread_join`、`thread_exit`、futex |
| `src/kernel/proc/proc.c` | `files_t`；线程组的退出（`proc_exit`、`thread_finish`、`group_kill_others`）、`waitpid` 回收线程、`thread_exec_prepare`、fork 复制页表时加锁并刷新 |
| `src/kernel/proc/signal.c` | 发给进程的信号选一个线程、`SIGCONT` 继续全部线程、停止的转发、处理方式与进程组作用于整个进程 |
| `src/kernel/fs/fs.c` | `file_put_if_shared`：放开一个不是最后一个的引用 |
| `src/kernel/proc/exec.c` | 新建并换上 `mm_t` |
| `src/kernel/syscall/` | 系统调用 56~60；`getpid` 返回组长的 pid；`brk` 加锁；`exec` 之前结束其他线程；fd 表的修改加锁；`arg_fd` 取文件时加引用、系统调用结束后放开 |
| `src/kernel/trap/trap_user.c` | 把线程自己的 `tf_va` 交给 trampoline |
| `src/user/lib/thread.c` | `thread_create/join/self`、`mutex_t`、`cond_t` |
| `src/user/test/test_18.c` | 测试 |
| `mk/user.mk`、`mk/options.mk` | 用户库加入 `thread.c`；对照开关 `NO_SHOOTDOWN=1` |

## 12.11 限制

- 只有主线程可以 `exec`：其他线程 `exec` 时要接管组长的 pid 和父子关系，没有实现。另外 `exec` 先结束其他线程再加载程序，如果加载失败（文件不存在等），其他线程也已经没了。Linux 是在确认新程序可以加载之后才结束其他线程。
- 不能 join 主线程，没有 `detach`：不 join 的线程结束后保持僵尸，进程结束时才回收，期间占着进程表的槽位。
- 每个进程最多 16 个线程（trapframe 槽位数），所有进程的线程共用 `N_PROC = 32` 个进程表槽位。
- 线程栈固定 64KB，下面没有保护页：栈溢出会写到相邻的 mmap 区域，而不是缺页。没有线程局部存储（`tp` 寄存器）。
- futex 只有一把全局锁，唤醒时扫描整个进程表；没有超时；只支持同一进程内（Astra 没有进程间共享内存）。
- TLB 刷新不区分地址，也不记录线程在哪些核上运行过，直接刷新其他所有核的全部 TLB；没有使用 ASID。
- 内核代替用户读写内存时，钉住页面后不持锁拷贝（12.5 节）。如果拷贝期间另一个线程 `fork`，这一页变成写时复制的共享页，拷贝写入的数据子进程也能看到；随后父进程的某个线程写这一页触发复制时，拷贝写入的数据只留在旧页上，父进程看不到。触发条件是 `read` 进某个缓冲区的同时另一个线程 `fork`，测试中没有出现过。Linux 的做法是 `fork` 时把被钉住的页面立即复制；Astra 的引用数不区分"钉住"与"共享"，没有实现。
- 信号：没有发给指定线程的 `tgkill`（`kill` 的目标恰好是某个线程号时，信号发给那个线程）；没有进程级的待处理信号，发给进程的信号直接挂在选中的那个线程上，即使它屏蔽了这个信号也不会改投别的线程。
- 组长已经 `thread_exit`、其他线程还在运行时，进程被停止不会通过 `waitpid` 报告给父进程（停止状态是从组长上读的）。
- `waitpid` 设计上允许任何线程调用：它睡在组长上，子进程退出时叫醒组长所在线程组中所有在等待的线程。但 `test_18` 只在主线程里调用过 `waitpid`，非主线程调用的情况没有测试。

---

> [← 上一章](11-job-control.md) · [文档索引](../README.md) · [下一章 →](13-fs-semantics.md)
