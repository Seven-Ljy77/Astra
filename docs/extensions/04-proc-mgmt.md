> [← 上一章](03-mlfq.md) · [文档索引](../README.md) · [下一章 →](05-rust-build.md)

# 4 系统信息与进程管理命令

## 4.1 背景：Linux 怎么提供这些信息

| 命令 | Linux 的做法 | Astra 的做法 |
| --- | --- | --- |
| `uname` | 系统调用 `uname(struct utsname *)` | 新增系统调用 `uname`（43） |
| `free` | 读 `/proc/meminfo`（内核在读时现场生成文本） | 扩展已有的 `memstat`（35），增加总页数 |
| `df` | 系统调用 `statfs` / `statvfs` | 新增系统调用 `statfs`（45） |
| `ps` | 遍历 `/proc/[pid]/stat` | 新增系统调用 `procinfo`（44），按进程表槽位读取 |
| `kill` | 系统调用 `kill(pid, sig)`，发送信号 | 新增系统调用 `kill`（46），只有“终止”这一种效果 |
| `uptime` | 读 `/proc/uptime`，或系统调用 `sysinfo` | 新增系统调用 `uptime`（47），返回时钟滴答数 |

Astra 没有 `/proc` 文件系统。现有的设备文件机制拿不到读偏移，无法让 `cat` 正确读到文件末尾，所以这里统一用系统调用实现，用户程序只负责格式化输出。以后可以在此基础上实现简易的 procfs。

## 4.2 新增与修改的系统调用

| 编号 | 用户态函数 | 返回的信息 | 内核实现 |
| --- | --- | --- | --- |
| 35（扩展） | `sys_memstat(memstat_t *)` | 在原有字段末尾增加 `total_kernel_pages`、`total_user_pages` | `pmem_init` 记录两个区域的初始页数，`pmem_total` 读取 |
| 43 | `sys_uname(utsname_t *)` | 系统名 `Astra`、主机名 `astra`、版本 `1.0-contest`、构建时间、架构 `riscv64`、CPU 核数 | 内核常量，构建时间来自编译器的 `__DATE__`、`__TIME__` |
| 44 | `sys_procinfo(slot, procinfo_t *)` | 第 `slot` 个进程表槽位的 pid、父进程 pid、状态、MLFQ 级别、进程名、累计 CPU 滴答、地址空间大小；槽位空闲时 pid 为 0；`slot` 越界返回 -1 | `proc_info`，持有该进程的锁读取 |
| 45 | `sys_statfs(statfs_t *)` | 块大小、数据区总块数、空闲块数、inode 总数、空闲 inode 数 | 位图空闲计数（见 4.4） |
| 46 | `sys_kill(pid)` | 成功 0；进程不存在、已经是僵尸、或者是 1 号进程时返回 -1（[第 7 章](07-signal.md)起多一个信号参数） | `proc_kill`（见 4.3） |
| 47 | `sys_uptime()` | 开机以来的时钟滴答数（1 滴答约 0.1 秒） | `timer_get_ticks` |
| 48 | `sys_waitpid(pid, &status, options)` | 等待指定子进程（`pid` 为 -1 时等待任意子进程）；`options` 为 `WAIT_NOHANG` 时不阻塞，子进程都还没退出就返回 0；没有符合条件的子进程返回 -1 | `proc_waitpid`，原来的 `proc_wait` 等于 `proc_waitpid(-1, addr, false)`（见 4.6） |

`ps` 的用法是从槽位 0 开始循环调用 `procinfo`，直到返回 -1。这样用户程序不需要知道进程表有多大，也不需要预先知道有哪些 pid。

进程名在 `exec` 时设置（程序路径的最后一级），所以 `ps` 显示的是 `sh`、`test_9` 这样的名字。1 号进程（initcode）没有经过 `exec`，名字为空，显示为 `(init)`。

“地址空间大小”（VSZ）= 代码+数据+堆的页数 + 用户栈页数 + 所有 mmap 区域的页数，和 Linux `ps` 的 VSZ 含义相同。它包括还没有真正分配的懒分配页，所以不是实际占用的物理内存（RSS）。
这些字段由进程自己修改，读取时没有加它的锁，读到的值可能稍有滞后，但只是显示用途。这里刻意不去遍历其他进程的页表：那个进程可能正在 `exec` 中替换并释放旧页表，遍历它不安全。

## 4.3 kill 的实现

> 本节描述本章完成时的做法。[第 7 章](07-signal.md)实现信号后，`proc_kill` 和 `p->killed` 已经删除，`kill` 改为发送信号（`proc_signal`）；下面“只做标记、让目标进程在安全的地方自己退出”的思路和各个可中断等待的检查点仍然适用。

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

被 kill 的进程退出码为 -1（和因非法访问被终止的进程相同），`wait` 能拿到这个值。（[第 7 章](07-signal.md)引入信号机制后，kill 改为发送 `SIGKILL`，退出码改为 137；`killed` 标记被待处理信号位图取代。）1 号进程（initcode，所有孤儿进程的收养者）不能被 kill。

## 4.4 文件系统空闲计数（df）

**原来的状况**：超级块里只有总块数和 inode 总数。要知道还剩多少空间，只能扫描位图：数据区有 1310720 个块，数据位图占 40 个块，每次 `df` 都扫描一遍太慢。

**现在**：`fs/bitmap.c` 维护两个计数 `free_blocks`、`free_inodes`。
- 挂载时（`fs_init` 的最后一步 `bitmap_count_init`）扫描一遍两个位图，统计其中的 0 位，作为初值。整字节为 0 时一次计 8 个。
- 之后 `bitmap_alloc_block`、`bitmap_alloc_inode` 成功时计数减 1，`bitmap_free_block`、`bitmap_free_inode` 时加 1，用原子操作修改。
- `statfs` 直接读计数，O(1)。

lab7/lab8 的测试模式（`TEST=1~7`）不做这次扫描：扫描会把位图块读进缓冲区，改变缓冲区的使用情况，影响 lab7 LRU 测试的输出。这种模式下 `statfs` 返回 -1。

## 4.5 命令一览

| 命令 | 用法 | 说明 |
| --- | --- | --- |
| `uname` | `uname [-a \| -s \| -n \| -r \| -v \| -m]` | 默认显示系统名；`-a` 显示全部 |
| `free` | `free` | 内核区、用户区和合计的总量、已用、空闲（KB），以及累计的 COW、懒分配缺页次数（[第 10 章](10-oom.md)起另有一行显示磁盘缓冲区借用的用户内存） |
| `df` | `df` | 磁盘数据区容量（KB）、已用、可用、使用率，以及 inode 总数、已用、空闲 |
| `ps` | `ps` | 每个进程的 PID、PPID、状态（`R` 运行、`r` 就绪、`S` 睡眠、`Z` 僵尸；[第 11 章](11-job-control.md)起还有 `T` 停止）、MLFQ 级别、CPU 时间（秒）、VSZ（KB）、名字 |
| `kill` | `kill pid...` | 终止进程（[第 7 章](07-signal.md)起支持 `kill -INT pid`、`kill -TERM -pgid` 等） |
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

## 4.6 shell 后台任务（`&`）与 `waitpid`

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
- 回收到一个 pid 时，找到它所属的任务，剩余阶段数减 1。全部阶段都回收后，按最后一个阶段的退出码报告：0 为 `Done`，-1 为 `Killed`（被 kill 或者非法访问），其他为 `Exit N`（[第 7 章](07-signal.md)起按信号区分为 `Interrupt`、`Killed`、`Terminated`、`Fault`）。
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

## 4.7 1 号进程回收孤儿进程（后续修复）

父进程先于子进程退出时，`proc_reparent()` 把子进程过继给 1 号进程（proczero，运行 `initcode`），由它负责回收。
但 `initcode` 原来只调用一次 `wait`，然后进入 `while (1);` 空循环。在 shell 中用按键脚本实际复现（嵌套一个 `sh`，在里面 `sleep 2 &` 后 `exit`，重复两次），观察到三个问题：

| 现象 | 原因 |
| --- | --- |
| shell 还在运行，屏幕上却出现 `======== test sucess ========` | 第一个孤儿退出后，`initcode` 唯一的那次 `wait` 回收的是它，而不是自己启动的 shell，于是打印了错误的结论 |
| 第二个孤儿一直停在 ZOMBIE 状态（`ps` 中 `7 1 7 Z ... sleep`） | 之后不再有人调用 `wait`；僵尸进程一直占着进程槽位（共 32 个）和内核页 |
| `ps` 中 init 的状态是 `R`，累计 CPU 时间从 3.0 秒涨到 10.8 秒 | `while (1);` 空循环一直占用 CPU，核也进不了 `wfi` 空闲 |

修复（`src/user/initcode.c`）：`initcode` 改为循环调用 `wait`。
- 回收到自己启动的程序时，根据退出状态打印测试结论；回收到被过继的孤儿时直接丢弃。
- 没有任何子进程时 `wait` 立即返回 -1，此时睡眠 1 秒再试，不再空转。

修复后用同样的按键脚本复查：两次 `ps` 中 init 都是 `S`、累计 CPU 时间 0.0，没有僵尸进程；结论行只在 shell 真正退出时出现一次。
`test_9` 增加了对应的检查（见 4.8 节最后三行）。孤儿检查要连做两轮：旧代码下第一个孤儿恰好会被那唯一一次 `wait` 回收，第二个才会留下僵尸。
用旧的 `initcode` 运行新的 `test_9`，实际输出为 `orphan #2 ...` 与 `pid 1 sleeps in wait ...` 两项 `[FAIL]`；修复后全部通过。

## 4.8 测试：`test_9`

运行：`make run PROG=test_9`，实际输出 23 项全部 `[ ok ]`：

| 检查项 | 验证的内容 |
| --- | --- |
| `uname` 返回 `Astra`、`riscv64`、2 个 CPU | uname |
| 总页数有效，空闲 ≤ 总量 | memstat 扩展 |
| 写一个 32KB 的文件，空闲块少 8 个、空闲 inode 少 1 个；删除后恢复 | statfs 计数随分配/释放正确增减 |
| 在进程表中找到自己，名字 `test_9`、状态 RUNNING；`slot` 越界返回 -1 | procinfo |
| `sleep(5)` 前后 `uptime` 增加约 5 个滴答 | uptime |
| kill 不存在的 pid、kill 1 号进程都失败 | kill 的参数检查 |
| 子进程出现在进程表中，父进程 pid 正确 | procinfo 的 ppid |
| kill 一个在用户态死循环的子进程，`wait` 得到它、退出码 -1（[第 7 章](07-signal.md)起为 137） | 返回用户态前退出 |
| 长时间 `sleep` 的子进程显示为 SLEEPING，kill 后立即退出 | 唤醒 + `timer_wait` 提前结束 |
| kill 一个阻塞在管道读上的子进程 | 唤醒 + `pipe_read` 提前返回 |
| 被 kill 的子进程 wait 之后不再出现在进程表中 | 资源正常回收 |
| 子进程还在运行时 `waitpid(WAIT_NOHANG)` 返回 0 | 不阻塞的等待 |
| 先退出的是另一个子进程，`waitpid(slow)` 仍然等到 slow，退出码 7 | 只等待指定的 pid |
| 另一个子进程还在，`waitpid(-1)` 收到它，退出码 3 | 没有被误收 |
| 没有子进程时 `waitpid(-1, WAIT_NOHANG)` 返回 -1 | 和“有子进程但还没退出”区分开 |
| 孤儿 #1：中间进程退出后，孙进程被 1 号进程收养（ppid 为 1），退出后被回收 | 4.7 节的修复 |
| 孤儿 #2：同上，再做一轮 | 4.7 节的修复（旧代码在这一项失败） |
| 10 个滴答内 1 号进程处于 SLEEPING，累计 CPU 时间最多增加 1 个滴答 | 4.7 节的修复（旧代码在这一项失败） |

## 4.9 限制

- 只有“终止”一种效果，没有信号机制：没有 `SIGINT`、`SIGSTOP`，也不能注册信号处理函数，所以 shell 里按 Ctrl-C 还不能中断前台程序。（信号、进程组和 Ctrl-C 已在[第 7 章](07-signal.md)实现）
- 没有作业控制：没有 `fg`、`bg`、`Ctrl-Z`，后台任务不能切回前台；也没有进程组，`kill` 一次只能终止一个进程。（进程组已在[第 7 章](07-signal.md)实现，作业控制已在[第 11 章](11-job-control.md)实现）
- `ps` 显示的是 VSZ，不是实际占用的物理内存（RSS）。
- 在磁盘 I/O 中的进程要等 I/O 完成才会退出。

## 4.10 代码位置

| 内容 | 位置 |
| --- | --- |
| 系统调用 43~48 | `src/kernel/syscall/sysfunc.c` |
| 进程信息、`waitpid` | `src/kernel/proc/proc.c` |
| 页数统计 | `src/kernel/mem/pmem.c` 的 `pmem_total` |
| 空闲块、inode 计数 | `src/kernel/fs/bitmap.c` |
| 命令 | `src/user/bin/{uname,free,df,ps,kill,uptime,sleep}.c`、`src/user/bin/sh.c`、`src/user/initcode.c` |
| 测试 | `src/user/test/test_9.c` |

---

> [← 上一章](03-mlfq.md) · [文档索引](../README.md) · [下一章 →](05-rust-build.md)
