> [← 上一章](06-rust-elf.md) · [文档索引](../README.md) · [下一章 →](08-gcc.md)

# 7 信号机制与 Ctrl-C

## 7.1 基础版本与拓展四的状况

- 基础版本没有任何进程间的异步通知，进程只能自己 `exit`，或者因非法访问被内核终止。
- 拓展四加入了 `kill`：在目标进程上设置 `killed` 标记，叫醒正在睡眠的目标；目标在返回用户态之前退出；6 处等待循环（管道读写、控制台读、`cons_wait`、`sleep`、`wait`）发现标记后提前返回。但它只有「终止」这一种效果。
- 控制台把 Ctrl-C 当作普通字符。shell 读命令行时自己处理 Ctrl-C（放弃本行），可一旦前台程序跑起来（例如 `sleep 100`、`cat`、死循环），就**没有办法中断它**：Astra 只有一个终端，没法另开一个去 kill。

## 7.2 现在的逻辑（概述）

把 kill 的「标记 + 叫醒 + 返回用户态前处理」推广成通用的信号机制，再在它之上实现 Ctrl-C：

1. **信号**：发送方只在目标上标记待处理信号并叫醒它；目标进程在返回用户态之前处理（投递）。处理方式有三种：默认动作（终止，退出码 `128 + 信号号`）、忽略、用户处理函数。
2. **用户处理函数**：内核把被打断时的用户现场压到用户栈上，让进程「返回」到处理函数；处理函数返回时经过用户库的 `__sigreturn` 桩代码调用 `sigreturn`，内核恢复现场，进程回到被打断的地方继续执行。
3. **进程组与前台进程组**：shell 把一行命令启动的全部进程放进一个新的进程组，并把控制台的前台进程组设为它；Ctrl-C 只向前台进程组发 `SIGINT`，不会打到 shell 自己和后台任务。

原来的 kill 就是发送 `SIGKILL`，6 处可中断的等待循环的代码不用修改，只是把检查的条件从 `killed` 换成「有需要立即处理的信号」。

## 7.3 信号与默认动作

编号与 Linux 一致：

| 编号 | 名称 | 默认动作 | 能否捕获、忽略 | 来源 |
| --- | --- | --- | --- | --- |
| 2 | `SIGINT` | 终止（退出码 130） | 能 | Ctrl-C、`kill -INT` |
| 9 | `SIGKILL` | 终止（退出码 137） | 不能，也不能被屏蔽 | `kill`（不带信号参数时的默认值） |
| 10 / 12 | `SIGUSR1` / `SIGUSR2` | 终止（138 / 140） | 能 | 测试与演示 |
| 15 | `SIGTERM` | 终止（退出码 143） | 能 | `kill -TERM` |

（[第 11 章](11-job-control.md)另外增加了 `SIGHUP`、`SIGCONT`、`SIGSTOP`、`SIGTSTP`、`SIGTTIN`，见 11.2 节。）

退出码采用 shell 的惯例 `128 + 信号号`（bash 中 Ctrl-C 后 `$?` 是 130），父进程从 `wait` 的退出码就能知道子进程是被哪个信号终止的。因非法访问被内核终止的进程仍然是 -1。

## 7.4 数据结构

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
    fpu_t  fpu;        // f0 ~ f31 和 fcsr (后来增加, 见 7.12)
} sigframe_t;
```

控制台 `console_t` 新增 `fg_pgid`，记录前台进程组（[第 18 章](18-pty-terminal.md)起改为每个终端一份的 `tty_t`）。

（[第 12 章](12-threads.md)加入线程后，这些字段仍在每个线程的 `proc_t` 上；处理方式与进程组由整个进程一起改，见 12.8 节。）

## 7.5 关键流程

### (a) 发送：`proc_signal(pid, sig)`

```
pid > 0: 目标是这个进程; pid < 0: 目标是进程组 -pid 的全部进程 (1 号进程不接收信号)
对每个目标 (持有它的锁):
    处理方式是 SIG_IGN 且不是 SIGKILL → 丢弃
    sig_pending |= 1 << sig
    目标在睡眠, 且这个信号没有被屏蔽 → 改为 RUNNABLE, 放进就绪队列
sig == 0 时只检查目标是否存在
```

发送方不碰目标的用户现场：目标可能正在另一个核上运行，或者正在内核里持有锁。

### (b) 投递：`signal_deliver()`，在 `trap_user_return` 中返回用户态之前调用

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

### (c) 返回：`__sigreturn` 与 `sigreturn`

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

### (d) 被打断的系统调用

可中断的等待被信号打断时，返回已经完成的部分，然后系统调用结束，返回用户态时投递信号：

| 等待 | 被打断时的返回值 |
| --- | --- |
| 读空管道 / 读控制台 | 已读到的字节数（可能为 0） |
| 写满管道 | 已写入的字节数 |
| `sleep` | 提前返回 |
| `wait` / `waitpid` | -1 |

没有实现系统调用的自动重启（Linux 的 `SA_RESTART`）。捕获信号的程序如果需要，要自己重新调用，例如 `test_11` 里等待子进程时，`waitpid` 被打断就重试。只有「待处理且未被屏蔽」的信号才会打断等待：被屏蔽的信号要等处理函数返回后才投递，也不会打断处理函数里的等待。

### (e) fork 与 exec

- fork：子进程继承处理方式、屏蔽位图和进程组，不继承待处理的信号。
- exec：用户处理函数恢复为 `SIG_DFL`（新程序里没有原来的函数），`SIG_IGN` 保持忽略。这与 POSIX 一致，shell 正是依靠这一点：它自己忽略 `SIGINT`，再在子进程里显式恢复默认动作。

## 7.6 Ctrl-C：进程组与前台进程组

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

## 7.7 系统调用

| 编号 | 调用 | 说明 |
| --- | --- | --- |
| 46 | `kill(pid, sig)` | 修改：增加信号参数；`pid < 0` 表示进程组 `-pid`；`sig = 0` 只检查目标是否存在 |
| 49 | `signal(sig, handler, restorer)` | 新增：设置处理方式，返回原来的；`SIGKILL` 和非法信号返回 -1。用户库包装成 `signal(sig, handler)`，自动传入 `__sigreturn` |
| 50 | `sigreturn()` | 新增：只由 `__sigreturn` 调用 |
| 51 | `setpgid(pid, pgid)` | 新增：`pid = 0` 表示自己，`pgid = 0` 表示以 pid 为组号；只能设置自己或自己的子进程 |
| 52 | `tcsetpgrp(pgid)` | 新增：设置控制台的前台进程组 |

`procinfo`（44）返回的信息增加 `pgid`。

## 7.8 用户态改动

- **`sh`**：建进程组、切换前台进程组、忽略 `SIGINT`；前台任务被 `SIGKILL` / `SIGTERM` 终止时打印 `Killed` / `Terminated`（被 Ctrl-C 中断时内核已经回显了 `^C`，不再多说）；后台任务结束时按退出码显示 `Done`、`Interrupt`、`Killed`、`Terminated`、`Fault`（非法访问）或 `Exit N`。
- **`kill`**：`kill pid...` 仍然发送 `SIGKILL`；`kill -INT pid`、`kill -TERM pid`、`kill -2 pid` 等发送指定信号；`kill -TERM -4` 向进程组 4 发送。
- **`ps`**：增加 PGID 列。
- **`test_9`**：kill 后的退出码由 -1 改为 137。

## 7.9 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/proc/signal.c` | 发送、投递、`sigreturn`、处理方式设置、fork/exec 时的继承与重置、`setpgid` |
| `src/kernel/proc/type.h` | 信号常量、`proc_t` 新字段、`sigframe_t`、`procinfo_t.pgid` |
| `src/kernel/proc/proc.c` | 进程分配时初始化信号字段、fork 继承、`waitpid` 被信号打断；删除原来的 `proc_kill` / `proc_killed` |
| `src/kernel/proc/exec.c` | exec 成功后调用 `signal_exec` |
| `src/kernel/trap/trap_user.c` | 返回用户态之前调用 `signal_deliver`（替代原来的 `killed` 检查） |
| `src/kernel/lib/console.c` | 行模式下的 Ctrl-C、`fg_pgid`、`cons_set_fg` |
| `src/kernel/fs/pipe.c` `src/kernel/trap/timer.c` | 可中断等待的检查改为 `proc_signal_pending` |
| `src/kernel/syscall/*` `src/user/lib/syscall_num.h` `src/user/lib/help.h` `src/user/lib/syscall.c` | 系统调用 46、49～52；用户库 `signal()` 与汇编桩代码 `__sigreturn` |
| `src/user/bin/sh.c` `src/user/bin/kill.c` `src/user/bin/ps.c` | shell 的进程组与前台切换、`kill` 的信号参数、`ps` 的 PGID 列 |
| `src/user/test/test_11.c` | 信号测试 |

## 7.10 测试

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
| 4 个进程各自在 f0~f31 和 fcsr 里放不同的值，同时空转 1.5 秒后值不变 | 进程切换保存浮点现场（7.12） |
| 处理函数改写全部浮点寄存器，被打断的代码的浮点寄存器不变 | sigframe 中的浮点现场（7.12） |
| fork 的子进程得到父进程的浮点寄存器；exec 之后浮点寄存器为 0 | fork、exec 的浮点现场 |
| 子进程正要阻塞在管道读、futex 上时发 `SIGKILL`，各重复 4000 次，它总能退出 | 信号不丢失唤醒（7.12） |
| 一个线程正要阻塞在 `thread_join` 上时主线程 `exit`，重复 1000 次，进程总能结束 | 同上 |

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
| test_10 | `test sucess` | 用例 2～6、16 共 6 个 FAIL（[第 6 章](06-rust-elf.md)所述 C 解析器不做的格式检查，预期结果） |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |


## 7.11 限制

- 没有作业控制：没有 `SIGSTOP` / `SIGCONT`、Ctrl-Z、`fg`、`bg`。进程组已经具备，作业控制还需要调度器支持「停止」状态、`waitpid` 支持报告停止的子进程。（已在[第 11 章](11-job-control.md)实现）
- 没有 `sigprocmask`、`sigaction` 的完整语义（只有处理期间自动屏蔽同一信号），没有 `SA_RESTART`，也没有 `SIGCHLD`。
- 发给另一个核上正在用户态运行的进程的信号，要等它的下一次时钟中断（最多 0.1 秒）才投递，没有用 IPI 立即打断它。
- 原始模式下 Ctrl-C 不产生信号。一个让控制台处于原始模式、又不处理 Ctrl-C 的程序只能用 `kill` 结束（Astra 只有一个终端，要事先让它在后台运行）。
- 因非法访问被内核终止的进程退出码仍为 -1，没有改成 Linux 的 `SIGSEGV`（139）。

## 7.12 后续修改：丢失的唤醒与浮点现场

### 信号落在"检查"与"睡下"之间

可中断的等待原来是这样写的：

```
while (条件不满足) {
    if (proc_signal_pending(p)) 放弃等待;     // 拿 p->lk 检查, 然后放开
    proc_sleep(chan, lock);                   // 再拿 p->lk, 改成 SLEEPING
}
```

发送方持有的是目标的 `p->lk`，不是等待用的 `lock`。如果另一个核恰好在这两行之间发信号，目标还是 `RUNNING`，发送方只标记、不唤醒；目标随后睡下，再也没有人叫醒它。`SIGKILL` 也不例外，所以 `kill -9` 偶尔杀不掉进程。这和经典的"丢失唤醒"是同一类问题：检查条件和进入睡眠必须在保护这个条件的锁里一次完成，而信号这个条件由 `p->lk` 保护。

现在增加 `proc_sleep_intr`：拿到 `p->lk` 之后再检查一次信号，有就不睡，没有就在同一段临界区里改成 `SLEEPING`。管道读写、控制台读、`cons_wait`、`sleep`、`waitpid`、`thread_join`、`futex_wait` 都改用它；磁盘、睡眠锁、日志的等待不可中断，仍然用 `proc_sleep`。`sleep` 和 `cons_wait` 本来每个滴答都会醒来重新检查，不会永远睡下去，一并改掉是为了写法统一。组长线程的 `waitpid` 和 `thread_join` 等待时持有的就是自己的 `p->lk`，原来也没有问题；非组长线程持有的是组长的锁，有同样的竞争。

`test_11` 在修改前的内核上运行 3 次，每次遇到第一次丢失就停止：

| 等待 | 第几轮出现"2 秒后仍在睡眠"（3 次运行） |
| --- | --- |
| 管道读 | 38、1714、574 |
| futex | 196、1193、1 |
| 非主线程的 `thread_join` | 1000 轮内未出现、未出现、815 |

修改后运行 12 次（默认、`RUST=0`、`FSLOG=0`、`SCHED=rr` 各 1 次，默认构建再重复 8 次），三种等待都没有再出现。竞争依赖时机，这不能证明没有竞争，但修改前每次运行都会出现。

### 浮点寄存器

原来进程切换和信号投递都不保存浮点寄存器。内核自己不用浮点，用户程序却可以用，多个使用浮点的进程会互相改写，也能看到别的进程留下的值。`test_11` 在修改前的内核上，4 个进程的浮点寄存器全部被改写。

现在浮点现场保存在 `proc_t` 中，进程离开 CPU 时按需保存，返回用户态之前按需装入，做法见 [architecture.md 第 5.1 节](../architecture.md#51-浮点现场)。与信号有关的是：投递时把 f0~f31 和 fcsr 一起压进 sigframe，`sigreturn` 时恢复，所以处理函数可以随意使用浮点。sigframe 从 264 字节增加到 528 字节；它在内核栈（当时为 4KB，[第 15 章](15-network.md)起为 8KB）上临时存放，`signal_deliver` 的栈帧是 672 字节（`-fstack-usage`）。

---

> [← 上一章](06-rust-elf.md) · [文档索引](../README.md) · [下一章 →](08-gcc.md)
