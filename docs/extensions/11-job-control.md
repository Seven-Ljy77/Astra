> [← 上一章](10-oom.md) · [文档索引](../README.md) · [下一章 →](12-threads.md)

# 11 作业控制：Ctrl-Z、fg、bg

## 11.1 原来的状况与问题

[第 4 章](04-proc-mgmt.md)给 shell 加了后台任务 `&` 和 `jobs`，[第 7 章](07-signal.md)加了信号、进程组和控制台前台进程组，Ctrl-C 只中断前台任务。但还缺"作业控制"：

- 前台命令一旦开始运行，就只能等它结束或者用 Ctrl-C 杀掉，不能先放到一边；
- 后台任务不能切回前台，也不能暂停；
- 进程只有"运行/就绪/睡眠/僵尸"几种状态，没有"停止"。`ps` 和 `waitpid` 都无从表达"暂停"。

要实现这些，需要内核和 shell 都做改动：

| 层次 | 需要什么 |
| --- | --- |
| 进程状态 | 新的状态 STOPPED：不在就绪队列里，也不在等待任何资源，只等 `SIGCONT` |
| 信号 | 停止信号 `SIGSTOP`（不能捕获）、`SIGTSTP`（Ctrl-Z）、`SIGTTIN`（后台读终端），以及 `SIGCONT` |
| `waitpid` | 父进程（shell）要能得知子进程被停止了 |
| 系统调用 | 进程在 `read` 等待键盘时按 Ctrl-Z，等待被打断；继续之后应当接着等，而不是返回"读到 0 个字节" |
| 控制台 | Ctrl-Z；不在前台的进程读控制台时停止它 |
| shell | 任务表记录被停止的任务；`fg`、`bg`、`jobs` |

## 11.2 状态与信号

新状态追加在枚举的最后（`STOPPED = 5`），前面各状态的编号不变（`test_9` 按编号检查 `SLEEPING = 3`）：

```
              停止信号 (signal_deliver → proc_stop)
   RUNNING ─────────────────────────────────────────▶ STOPPED
      ▲                                                  │
      │ 调度                            SIGCONT / SIGKILL │
      └──────────── RUNNABLE ◀──────────────────────────┘
```

新增的信号（编号与 Linux 一致）：

| 编号 | 名称 | 默认动作 | 能否捕获、忽略 | 来源 |
| --- | --- | --- | --- | --- |
| 1 | `SIGHUP` | 终止（129） | 能 | 父进程退出时，发给被停止的孤儿进程 |
| 18 | `SIGCONT` | 继续 | 能（处理函数在继续之后运行） | `fg`、`bg`、`kill -CONT` |
| 19 | `SIGSTOP` | 停止 | 不能，也不能被屏蔽 | `kill -STOP` |
| 20 | `SIGTSTP` | 停止 | 能 | Ctrl-Z |
| 21 | `SIGTTIN` | 停止 | 能 | 不在前台的进程读控制台 |

### 发送时就生效的部分（`signal_send_locked`）

- **`SIGCONT`**：发送时立即把 STOPPED 的进程放回就绪队列，并丢弃还没投递的停止信号。默认动作就是"继续"，已经完成，所以不再标记为待处理；只有设置了处理函数时才标记，继续之后运行处理函数。
- **停止信号**：丢弃还没投递的 `SIGCONT`。先停后继续、先继续后停，结果都以后发的为准。
- **`SIGKILL`**：除了原来的叫醒睡眠进程，还把 STOPPED 的进程放回就绪队列，让它在返回用户态之前退出。

### 投递时执行的部分（`signal_deliver`）

投递改成一个循环：取出一个信号，按处理方式执行；如果是停止，就调用 `proc_stop` 让出 CPU，被继续之后回到循环开头，再看有没有别的待处理信号（例如继续之后紧接着的 `SIGINT`）。

```
signal_deliver():
    loop:
        取出编号最小的可投递信号 sig (SIGKILL 优先); 没有就返回
        SIGKILL、SIGSTOP 一律按默认动作
        忽略                → 下一个
        用户处理函数        → 建立信号帧, 返回 (与第 7 章相同)
        SIGCONT 默认        → 下一个 (发送时已经继续了)
        其他终止类          → proc_exit(128 + sig)
        停止类:
            上一次系统调用可以重新执行 → pc -= 4, 恢复 a0 (见 11.3)
            proc_stop(sig)  → 睡到 SIGCONT / SIGKILL
```

`proc_stop` 和 `proc_exit` 一样按"先父后子"加锁：设置 STOPPED、记下信号、清除"已报告"标记，叫醒在 `waitpid` 里等待的父进程，然后 `proc_sched()`。

有一个容易漏掉的竞争：`signal_deliver` 取出停止信号之后、`proc_stop` 真正设置 STOPPED 之前，另一个核可能发来 `SIGCONT`。这时进程还不是 STOPPED，`SIGCONT` 什么也没做；如果 `proc_stop` 照常停止，这个 `SIGCONT` 就丢了，进程会一直停着。解决办法是进程里的 `cont_seen` 标记：取出停止信号时清零，发送 `SIGCONT` 时置位，`proc_stop` 拿到锁后看到它被置位就不再停止。

## 11.3 被停止打断的系统调用重新执行

在 shell 里运行 `cat`，它阻塞在 `read` 上等键盘；按下 Ctrl-Z，`SIGTSTP` 叫醒它，控制台的等待循环发现有信号，返回已经读到的 0 个字节。如果什么都不做，`cat` 停止，`fg` 继续之后它从 `read` 返回 0，以为是文件结束，直接退出了。Linux 用 `-ERESTARTSYS` 解决这个问题：信号的结果不是运行处理函数时，就让系统调用重新执行。Astra 做法相同：

1. `syscall()` 在调用处理函数之前记下 `a0`（第一个参数，返回值会覆盖它），清除 `sys_intr`。
2. 可中断的等待在"因为信号而放弃、还没有做任何事"时调用 `proc_mark_interrupted()` 设置 `sys_intr`。目前有：控制台读（没读到字节时）、管道读、管道写（一个字节都没写时）、`sleep`、`waitpid`，以及 11.4 节的 `SIGTTIN`。
3. `syscall()` 返回后把 `sys_intr` 转成 `sys_restart`（`exec`、`sigreturn` 除外）。
4. `signal_deliver` 只在**紧接着系统调用的那一次**看 `sys_restart`。投递的信号是停止时，把 `epc` 退回 4 个字节（回到 `ecall`）、恢复 `a0`。进程继续运行时重新执行这个系统调用。
5. 信号的结果是终止、运行处理函数、被忽略时不重新执行，行为与原来相同（`read` 返回已读的部分，`sleep` 提前结束）。

`sleep` 重新执行时会从头再睡 N 个滴答，所以总时间比原来请求的长。`test_17` 第 5 项只检查它没有提前返回。

## 11.4 控制台：Ctrl-Z 与 `SIGTTIN`

- 行模式下的 Ctrl-Z 与 Ctrl-C 的处理相同：丢弃正在编辑的半行，回显 `^Z`，释放控制台锁之后向前台进程组发送 `SIGTSTP`。原始模式下 Ctrl-Z 和其他字节一样交给程序（shell 读命令行时不会被停止，vim 自己处理按键）。
- `cons_read` 开头检查：设置了前台进程组，而调用者不在这个组里时，向调用者的进程组发送 `SIGTTIN`，标记"可以重新执行"并返回 0。进程停止；shell 用 `fg` 把它放到前台、继续之后，`read` 重新执行，这次在前台，可以正常读。
- 忽略 `SIGTTIN` 的进程照常读。否则它看到的会是"读到 0 个字节"，当成文件结束（例如 shell 自己）。Linux 在这种情况下返回 `EIO`。

shell 启动的后台任务（`&`）第一个阶段的标准输入是 `/dev/null`（[第 4 章](04-proc-mgmt.md)），碰不到 `SIGTTIN`。会碰到的是"在前台启动、Ctrl-Z 停止、再用 `bg` 放到后台"的任务，它的标准输入仍然是控制台。

## 11.5 `waitpid` 报告停止、孤儿进程

- `sys_waitpid` 新增选项 `WAIT_UNTRACED = 2`：子进程处于 STOPPED 且这次停止还没报告过时，返回它的 pid，状态为 `0x7f000000 | 信号`，不回收它。用户态用 `WIFSTOPPED(s)`、`WSTOPSIG(s)` 判断。正常退出码不会是这种形式（退出码是 `int`，信号终止是 128+sig）。每次停止只报告一次（`stop_reported`），否则 shell 的 `reap_jobs` 循环会一直拿到同一个停止的子进程。
- 原来 `waitpid` 在没有子进程和有信号这两种情况下都返回 -1；现在分开处理，只有"因为信号放弃"才标记可以重新执行。
- **孤儿进程**：shell 退出后，它停止的任务再也没有人会让它继续，会一直占着进程表槽位。POSIX 规定成为孤儿的进程组中有停止的进程时，向组里发 `SIGHUP` 和 `SIGCONT`。Astra 没有维护"孤儿进程组"，做了简化：`proc_reparent` 把被停止的子进程过继给 init 时，直接给它发 `SIGHUP` + `SIGCONT`，默认动作让它终止，由 init 回收。

## 11.6 shell：任务表、`fg`、`bg`、`jobs`

任务表原来只记录 `&` 启动的后台任务，现在每个任务还有进程组号 `pgid` 和 `stopped` 标记，被 Ctrl-Z 停止的前台任务也登记进来。和 bash 一样有"当前任务"（`jobs` 中标 `+`，`fg`/`bg` 不带参数时的对象），是最近一个被停止或放到后台的任务。

| 命令或事件 | 做什么 |
| --- | --- |
| shell 启动 | 忽略 `SIGINT`、`SIGTSTP`、`SIGTTIN`（不能把 shell 自己停住）；子进程 exec 之前恢复默认动作 |
| 前台命令 | `wait_fg`：交出控制台前台，对每个阶段 `waitpid(pid, WAIT_UNTRACED)`；有一个阶段报告停止就算整个任务停止（Ctrl-Z 发给了整个进程组），登记进任务表，打印 `[n]+  Stopped …`，收回前台 |
| `jobs` | 先回收一次（不重复打印停止通知），再列出 `Running` / `Stopped` |
| `fg [%n]` | 打印命令行，先交出前台、再向进程组发 `SIGCONT`，然后 `wait_fg`。顺序不能反：如果先继续，它可能在交出前台之前就去读控制台，又收到 `SIGTTIN` |
| `bg [%n]` | 向进程组发 `SIGCONT`，标记为运行，打印 `[n]+ … &` |
| 显示提示符之前 | `reap_jobs` 用 `WAIT_NOHANG \| WAIT_UNTRACED`：后台任务结束时报告 Done 等，被停止时（`SIGTTIN`、`kill -STOP`）报告 Stopped |
| `exit` | 有停止的任务时，第一次只提醒 `There are stopped jobs.`；紧接着再 `exit` 就退出，停止的任务按 11.5 节由内核处理 |

## 11.7 测试

### `test_17`：内核语义

`make run PROG=test_17` 的实际输出：

```
[ ok ] SIGSTOP cannot be caught or ignored
[ ok ] waitpid(WAIT_UNTRACED) reports SIGSTOP
[ ok ] stopped process is in state T and uses no CPU
[ ok ] a stop is reported only once
[ ok ] SIGCONT makes it run again
[ ok ] running child is killed afterwards
[ ok ] SIGTSTP stops a process by default
[ ok ] SIGKILL ends a stopped process
[ ok ] child blocks in pipe read
[ ok ] blocked reader is stopped
[ ok ] it stays stopped although data arrived
[ ok ] after SIGCONT the read restarts and gets the data
[ ok ] an interrupted sleep restarts after SIGCONT
[ ok ] a SIGTSTP handler runs instead of stopping
[ ok ] stopped orphan gets SIGHUP and SIGCONT and exits
[ ok ] background reader of the console is stopped by SIGTTIN
all checks passed
```

几项的做法：

- **重新执行管道读**：子进程阻塞在管道读上，父进程发 `SIGTSTP`，确认它停止后再往管道里写一个字节。此时子进程仍然是 T 状态；发 `SIGCONT` 后，子进程的退出码就是读到的字节 `'x'`。如果没有重新执行，`read` 会返回 0，退出码是 200。
- **重新执行 sleep**：子进程 `sleep(20)`，3 个滴答后被停止，停 3 个滴答再继续，检查从开始到返回经过了不少于 20 个滴答。
- **孤儿**：子进程 A fork 出 B，B 用 `SIGSTOP` 停止自己；A 确认后退出。B 继续后是死循环，只有 `SIGHUP` 能让它结束，测试检查 2 秒内 B 从进程表消失（或成为僵尸）。
- **`SIGTTIN`**：测试进程自建进程组并设为前台，子进程另建一组后读标准输入。

连续运行 5 次（`TESTS=17 scripts/regress.sh`）全部通过，每次 11~13 秒。

### `scripts/jobctl.sh`（`make jobtest`）：按键

Ctrl-Z、`fg`、`bg` 需要键盘，用命名管道模拟（与回归脚本共用 `scripts/lib.sh`）：启动 shell，依次输入下面的按键，检查输出中出现了预期的文字。实际输出（去掉了行编辑器逐字符重画提示符的部分；`ERROR: ` 是用户库给标准错误输出加的前缀）：

```
/ $ sleep 50
^Z
[1]+  Stopped    sleep 50
/ $ jobs
[1]+  Stopped    sleep 50
/ $ ps
  PID  PPID  PGID S PRI   TIME      VSZ NAME
    1     0     1 S   0    0.0        8 (init)
    2     1     1 S   0    0.0       12 update
    3     1     3 S   0    0.0       36 sh
    4     3     4 T   0    0.0       12 sleep
    5     3     5 R   0    0.0       12 ps
/ $ bg
[1]+ sleep 50 &
/ $ jobs
[1]+  Running    sleep 50
/ $ fg
sleep 50
^C
/ $ cat
^Z
[1]+  Stopped    cat
/ $ bg
[1]+ cat &
/ $ jobs
[1]+  Stopped    cat
/ $ fg
cat
hello job control
hello job control
/ $ sleep 100
^Z
[1]+  Stopped    sleep 100
/ $ exit
ERROR: There are stopped jobs.
/ $ exit
```

13 项检查连续运行 3 次全部通过，每次 20~22 秒。最后一个 `sleep 100` 在 shell 退出时处于停止状态，按 11.5 节由内核发送 `SIGHUP` 让它结束；shell 退出后控制台上看不到它，内核侧的这条路径由 `test_17` 的孤儿一项检查。
脚本后来在最前面增加了 1 项，检查 Tab 补全命令名时不列出目录（[2.5 节](02-pipe-shell.md)），现在共 14 项。

## 11.8 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/proc/type.h` | `STOPPED` 状态、新信号、`WAIT_STOPPED_STATUS`；进程中的 `stop_sig` `stop_reported` `cont_seen` 与重新执行用的 `sys_a0` `sys_intr` `sys_restart` |
| `src/kernel/proc/signal.c` | `signal_send_locked` 中 `SIGCONT` 与停止信号的互相取消；`signal_deliver` 的循环、停止与重新执行；`SIGSTOP` 不能捕获 |
| `src/kernel/proc/proc.c` | `proc_stop`；`proc_waitpid` 的 `untraced`；`proc_reparent` 中的孤儿处理 |
| `src/kernel/syscall/syscall.c` | 记录 `a0`、设置 `sys_restart` |
| `src/kernel/lib/console.c` | Ctrl-Z；`cons_read` 的 `SIGTTIN` |
| `src/kernel/fs/pipe.c`、`src/kernel/trap/timer.c` | 可中断等待处调用 `proc_mark_interrupted` |
| `src/user/bin/sh.c` | 任务表、`wait_fg`、`fg` `bg` `jobs`、`exit` 提醒 |
| `src/user/bin/ps.c`、`src/user/bin/kill.c`、`src/user/lib/help.h` | 状态 `T`；新信号名；`WAIT_UNTRACED`、`WIFSTOPPED`、`WSTOPSIG` |
| `src/user/test/test_17.c`、`scripts/jobctl.sh` | 测试 |

## 11.9 限制

- 停止是逐个进程的，不是 Linux 那样的"线程组停止"。写这一章时 Astra 还没有线程，所以这里没有区别（后续：[第 12 章](12-threads.md)加入线程后，一个线程停止时整个进程的线程都停止）；但管道各阶段是各自停止的，shell 看到第一个阶段报告停止就认为整个任务停止了。
- 没有真正的"孤儿进程组"判断：只在被停止的进程过继给 init 时发 `SIGHUP` + `SIGCONT`；父进程还在但整个进程组已经成了孤儿的情况不处理。
- 不在前台的进程**写**控制台不会收到 `SIGTTOU`（Linux 默认也允许写，只有设置了 `TOSTOP` 才停止）；`tcsetpgrp` 也没有检查调用者是否在前台。
- 写这一章时只有一个控制台，没有控制终端的概念（后续：[第 18 章](18-pty-terminal.md)加入伪终端后，进程记录自己的控制终端，终端挂断时产生 `SIGHUP`；仍然没有 `setsid` 和完整的会话）。
- 重新执行只覆盖 11.3 节列出的等待；磁盘 I/O、睡眠锁的等待本来就不可中断，不受影响。没有 `SA_RESTART`：信号的结果是运行处理函数时，系统调用不重新执行（与第 7 章相同）。
- 没有 `SIGCHLD`：shell 在显示提示符之前用 `WAIT_NOHANG` 轮询后台任务的状态变化，而不是被通知。

---

> [← 上一章](10-oom.md) · [文档索引](../README.md) · [下一章 →](12-threads.md)
