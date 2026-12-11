> [← 上一章](09-fs-log.md) · [文档索引](../README.md) · [下一章 →](11-job-control.md)

# 10 内存耗尽时内核不 panic

## 10.1 基础版本的逻辑与问题

物理内存分成两个区域（`mem/pmem.c`）：

| 区域 | 大小 | 用途 |
| --- | --- | --- |
| 内核页区 | `KERN_PAGES = 1024` 页（4MB） | 页表、trapframe、内核栈、管道、exec 参数缓冲、磁盘缓冲区的数据页 |
| 用户页区 | 约 31000 页（约 122MB） | 用户程序的代码、数据、堆、栈 |

`pmem_alloc` 申请不到页面就 panic。[第 1 章](01-cow-lazy.md)给缺页处理、`brk` 改用了可以失败的 `pmem_alloc_reserve`，用户页耗尽时只终止出错的进程；但页表页仍然用 `pmem_alloc` 申请：

- `vm_getpte(..., alloc = true)` 需要新的一级页表时调用 `pmem_alloc(true)`；
- `vm_mappages` 拿到 NULL 时 `assert` 失败；
- `proc_alloc`（trapframe、顶级页表）、`fork` 复制页表、`exec` 建立新页表、`exec` 的参数缓冲区，同样直接调用 `pmem_alloc`。

每个用户进程的页表都从内核页区分配，而页表页的数量取决于进程访问了多少个不同的 2MB 区间（一个末级页表页管 512 个页面）。所以普通用户程序就能让内核 panic：

```c
/* 30 个子进程, 每个把堆扩大 100MB, 每隔 2MB 访问一个字节 */
for (int i = 0; i < 30; i++)
    if (sys_fork() == 0) {
        uint64 base = sys_brk(0);
        sys_brk(base + 100 * MB);
        for (uint64 off = 0; off < 100 * MB; off += 2 * MB)
            *(volatile char *)(base + off) = 1;
        ...
    }
```

每个子进程只用了 50 个用户页，却要用约 50 个页表页。修改之前实际运行这段程序（开始时空闲内核页 815 个），内核打印 `panic! Kernel Memory Exhausted` 并停止。这和 [design.md](../design.md) 中"用户程序传入的任何参数都不能让内核 panic"的说法相矛盾。

另一个问题是磁盘缓冲区：它可以一直申请内核页，直到只剩 `BUFFER_KERN_RESERVE = 256` 个空闲页为止，而且不会主动归还。读写过几 MB 文件之后，空闲内核页从 814 降到约 300（10.5 节实测），这些页面里的内容随时可以丢掉，却挤占了页表的空间。

## 10.2 现在的逻辑（概述）

- 页表页申请失败时 `vm_getpte` 返回 NULL，`vm_mappages` 撤销本次调用已经建立的映射、返回 -1；错误沿调用链一层层传回去。
- 系统调用失败：`fork`、`exec`、`brk` 返回 -1，调用者原有的状态不变。
- 缺页失败：返回新的错误码 `UVM_NOMEM`，内核打印 `process N killed: out of memory (page fault at ...)` 并终止这个进程。别的进程和内核继续运行。
- 内核页耗尽时，先让磁盘缓冲区交还不活跃的页面再重试一次。这和 Linux 在内存紧张时回收页缓存（page cache）是同一个思路。
- 只在启动阶段使用的分配（内核页表、内核栈、第一个进程、日志头）仍然用会 panic 的 `pmem_alloc`：那时内存一定够用，失败说明配置错误。

## 10.3 错误怎么传回去

| 层 | 函数 | 内存不足时 |
| --- | --- | --- |
| 页表 | `vm_getpte(alloc = true)` | 返回 NULL（已经分配的上一级页表页留在页表里，销毁页表时一起回收） |
| | `vm_mappages` | 撤销本次调用已建立的映射（不释放物理页），返回 -1；声明为 `warn_unused_result`，加上 `-Werror`，忽略返回值的调用者编译不过 |
| 用户地址空间 | `uvm_fault` 懒分配 | 释放刚申请的用户页，返回 `UVM_NOMEM` |
| | `cow_break` | 返回 `UVM_NOMEM` |
| | `uvm_heap_grow` | 撤销本次新增的全部页面，堆保持原样，返回 -1 |
| | `uvm_ustack_grow` | 撤销本次新增的全部页面，栈保持原样，返回 -1（见下文的旧 bug） |
| | `copy_range` / `uvm_copy_pgtbl` | 放弃刚加上的引用数，返回 -1；已经复制的部分由调用者销毁子进程页表时回收 |
| 进程 | `proc_pgtbl_init` | 返回 NULL |
| | `proc_alloc` | 放回进程槽位，返回 NULL |
| | `proc_fork` | `proc_free(child)` 销毁子进程，返回 -1 |
| | `proc_exec` / `prepare_stack` | 销毁新页表，返回 -1，原程序不受影响 |
| 系统调用 | `sys_exec` 参数缓冲区、`/dev/zero` 的读缓冲区 | 返回 -1 / 读到 0 字节 |
| 陷阱 | `trap_user.c` | `uvm_fault` 返回 `UVM_NOMEM` 时打印原因并 `proc_exit(-1)` |

顺带修复了栈增长的一个旧 bug：`uvm_ustack_grow` 一次可能要增长多页，原来中途申请失败时直接返回 -1，已经映射的那几页留在页表里，`ustack_npage` 却没有更新。下次再增长到这里，`vm_mappages` 发现这一页已经有映射，触发 `assert` panic。现在失败时撤销本次新增的所有页面。（这个 bug 是读代码发现的，要在一次系统调用的缺页中恰好碰到内存不足才会触发，没有单独构造测试。）

## 10.4 磁盘缓冲区交还页面

```
pmem_alloc_reserve(in_kernel, reserve):
    page = 从空闲链表取一页 (空闲页数 <= reserve 时失败)
    if page == NULL 且 申请的是内核页 且 reserve == 0 且 注册了回收函数:
        回收函数(32)            ← 磁盘缓冲区交还最多 32 个不活跃 buffer 的页面
        交还了至少一页 → 再试一次
    return page
```

- 回收函数就是 lab7 已有的 `buffer_freemem`：从不活跃链表的尾部（最久没用的）开始，释放 buffer 持有的数据页，并把它从哈希表中删掉（内容作废，下次访问重新读盘）。不活跃链表里的 buffer 引用数都是 0：没有人正在使用，日志事务中被钉住的块（[第 9 章](09-fs-log.md)）也不在这里，所以丢掉它们是安全的。
- mem 模块不直接调用 fs 模块：`buffer_init` 通过 `pmem_set_reclaim(buffer_freemem)` 注册回收函数。lab7/lab8 的测试（`TEST≠0`）不注册，它们观察缓冲区行为的输出保持不变（`make labtest` 验证）。
- 只有 `reserve == 0` 的申请（页表、trapframe 等）才触发回收。磁盘缓冲区自己申请页面时 `reserve = 256`，并且持有缓冲区的自旋锁，不能再回调回收函数，否则会自己等自己。
- 锁的顺序：调用回收函数时已经释放了内核页区的锁；`buffer_freemem` 持有缓冲区锁时会再拿内核页区的锁（释放页面），所有路径都是"缓冲区锁 → 内核页区锁"这一个方向。`proc_alloc` 持有进程锁时会走到这里，而缓冲区的代码从不在持有缓冲区锁时去拿进程锁（不调用 `proc_wakeup`），所以没有反向的嵌套。

## 10.5 测试：`test_16`

运行：`make run PROG=test_16`。实际输出（去掉了 10 行 `process N killed: out of memory` 和空行）：

```
free kernel pages 813 of 1024, free user pages 31284 of 31295
after reading a 2MB file: free kernel pages 300
[ ok ] the buffer cache holds at least 200 kernel pages
[ ok ] parent touches its heap every 2MB (60MB)
parent page tables: about 29 kernel pages
fork failed after 22 children, free kernel pages 30
[ ok ] fork returns -1 when kernel pages run out (not the process limit)
[ ok ] the buffer cache gave back pages under memory pressure
children: 14 finished, 8 killed (out of memory), 0 other
[ ok ] children that cannot get page tables are killed, the kernel keeps running
[ ok ] the other children finish normally
two children touching 73 MB each: 0 finished, 2 killed
[ ok ] a child that runs out of user pages is killed, the kernel keeps running
afterwards: free kernel pages 799, free user pages 31255
[ ok ] all user pages are returned
[ ok ] all kernel pages used by the children are returned
fork and exec still work
[ ok ] fork + exec work again
all checks passed
```

| 步骤 | 做法 | 说明 |
| --- | --- | --- |
| 1 | 写入并读回一个 2MB 的文件 | 磁盘缓冲区占住约 500 个内核页 |
| 2 | 父进程每隔 2MB 访问一次堆（共 60MB），页表约 29 页；然后不断 fork | 每个子进程要复制一份页表。fork 在第 22 个子进程之后返回 -1，此时远没有达到进程数上限（32）。22 个子进程共用掉 600 多个内核页，fork 之前空闲的只有约 270 个，其余的来自磁盘缓冲区交还的页面 |
| 3 | 让这 22 个子进程各自再稀疏地访问 40MB 新的堆，访问完先睡 0.5 秒再退出 | 内核页已经耗尽：申请不到页表页的子进程被终止（退出码 -1），它们退出时释放的页表让其余的子进程得以完成 |
| 4 | 两个子进程各自访问 60% 的空闲用户页 | 用户页耗尽，进程被终止 |
| 5 | 全部结束后 | 空闲用户页与第 2 步之后完全相同（没有泄漏）；空闲内核页不少于第 2 步之后（磁盘缓冲区交还的页面没有再被占满）；fork + exec 正常 |

连续运行 6 次全部通过，第 3 步每次都是 14 个完成、8 个被终止。

第 3 步的子进程访问完内存后先睡 0.5 秒再退出，是后来加的。最初的版本访问完立即退出：先完成的子进程退出时归还页表，后面的子进程又够用了，被终止的个数取决于子进程的执行顺序（当时 5 次运行为 15~19 个）。调度器改为按实际运行时间记账（[第 3 章 3.11 节](03-mlfq.md)）以后，被唤醒的子进程常常能在一个时间片内跑完，几乎是依次执行，三轮回归中被终止的个数分别为 2、1、0，为 0 的那一次检查失败。现在所有子进程同时持有页表，结果不再取决于调度。第 4 步中两个子进程同时在抢用户页，各自都在中途耗尽，实测 5 次都是两个都被终止；测试只要求至少一个被终止、内核继续运行。

## 10.6 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/mem/kvm.c` | `vm_getpte` 可以失败；`vm_mappages` 返回值与失败时撤销；启动时用 `kvm_map` 断言成功 |
| `src/kernel/mem/pmem.c` | `pmem_set_reclaim`、内核页耗尽时回收后重试 |
| `src/kernel/mem/uvm.c` | 缺页、COW、堆、栈增长、fork 复制页表的失败处理；栈增长失败时撤销 |
| `src/kernel/mem/type.h`、`method.h` | `UVM_NOMEM`；`vm_mappages` 的 `warn_unused_result` |
| `src/kernel/proc/proc.c`、`exec.c` | `proc_alloc`、`proc_fork`、`proc_exec` 的失败路径 |
| `src/kernel/trap/trap_user.c` | 内存不足时打印原因并终止进程 |
| `src/kernel/fs/buffer.c` | 注册 `buffer_freemem` 为回收函数 |
| `src/kernel/syscall/sysfunc.c`、`src/kernel/fs/device.c` | exec 参数缓冲区、`/dev/zero` 读缓冲区可以失败 |
| `src/user/test_16.c` | 测试 |

## 10.7 限制

- 没有 OOM killer 的"选择"：谁在申请内存时失败就终止谁，可能是正在做正事的进程，而不是占内存最多的那个。Linux 会挑选占用最多的进程终止。
- 没有对单个进程的页表做配额：一个进程可以用掉几乎全部内核页，让别的进程 fork 失败。
- 用户页耗尽时，几个同时增长的进程可能都在中途失败（10.5 节第 4 步），没有让其中一个先完成的机制。
- 没有换页（swap）。
- 内核页区与用户页区的大小在编译时固定，内核页用完时不能向用户页区借。

---

> [← 上一章](09-fs-log.md) · [文档索引](../README.md) · [下一章 →](11-job-control.md)
