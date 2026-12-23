# Astra 文档索引

> [返回项目首页](../README.md)

## 阅读顺序

| 想了解 | 先读 |
| --- | --- |
| 整体思路、重点与创新点、测试与性能数据汇总 | [highlights.md](highlights.md)：一页总览，各项都链接到详细章节 |
| Astra 能做什么，实际运行起来是什么样 | [demo.md](demo.md)：按场景的功能演示，`make demo` 可以自动重现 |
| 作品解说视频 | [百度网盘](https://pan.baidu.com/s/1HQXR2Tc_3l6LPuSt5ynJ_w?pwd=5kig)，提取码 `5kig` |
| 内核由哪些模块组成、它们怎么配合 | [architecture.md](architecture.md)：分层结构、启动流程、地址空间、系统调用路径、文件系统格式、测试一览 |
| 课程实验（基础版本）各阶段做了什么 | [labs.md](labs.md)：lab1 ~ lab9 的功能、源码与验证结果 |
| 在基础版本之上做了哪些拓展 | 下面的[拓展改造](#拓展改造)表，每一章一个文件 |
| make 有哪些命令和参数、默认值是什么、什么时候要 `make clean` | [make.md](make.md)：参数速查表与常用组合 |
| 怎么运行测试、CI 做了什么 | [testing.md](testing.md)：`make test / labtest / crashtest / jobtest`、预期失败、GitHub Actions |
| 用 Astra 讲课或布置练习 | [teaching.md](teaching.md)：按主题的阅读路线、对照开关的课堂实验、练习题 |
| 从课程实验到现在的开发过程 | [history.md](history.md)：各阶段的时间与内容 |
| 比赛要求披露的内容 | [design.md](design.md)：基础版本、增量贡献、回归测试、引用来源、AI 工具使用说明 |

## 文件一览

```
docs/
├── README.md            本文件
├── highlights.md        设计总览：思路、重点与创新点、测试汇总
├── demo.md              功能演示 (make demo)
├── images/              校徽、架构图与功能演示的截图
├── architecture.md      架构总览
├── labs.md              lab1 ~ lab9（基础版本 base-lab9）
├── design.md            基础版本、增量贡献、引用来源与 AI 工具
├── make.md              make 命令与参数速查
├── testing.md           自动化测试与持续集成
├── teaching.md          教学使用指南
├── history.md           开发历程
└── extensions/          拓展改造，每章一个文件
    ├── 01-cow-lazy.md
    ├── 02-pipe-shell.md
    ├── 03-mlfq.md
    ├── 04-proc-mgmt.md
    ├── 05-rust-build.md
    ├── 06-rust-elf.md
    ├── 07-signal.md
    ├── 08-gcc.md
    ├── 09-fs-log.md
    ├── 10-oom.md
    ├── 11-job-control.md
    ├── 12-threads.md
    ├── 13-fs-semantics.md
    ├── 14-references.md
    ├── 15-network.md
    ├── 16-python.md
    ├── 17-code.md
    ├── 18-pty-terminal.md
    └── 19-astracode.md
```

## 拓展改造

每一章都按"基础版本原来怎么做 → 存在什么问题 → 现在怎么做 → 关键流程 → 代码在哪里 → 怎么测试 → 限制"的顺序组织，可以对照源码阅读。
文中的测试输出和性能数据都来自 QEMU（virt 机器，2 核）上的实际运行；QEMU 的时钟是模拟时钟，耗时类数据只用于相对比较。

| 章 | 主要内容 | 主要文件 | 新增系统调用 | 测试 | 对照开关 |
| --- | --- | --- | --- | --- | --- |
| [1 写时复制与懒分配](extensions/01-cow-lazy.md) | fork 不复制数据页；堆/mmap/栈按需分配；统一缺页处理 | `mem/pmem.c` `mem/uvm.c` `trap/trap_user.c` | 35 `memstat` | `test_6` | `EAGER_FORK=1` |
| [2 管道与 shell](extensions/02-pipe-shell.md) | 管道、重定向、控制台原始模式与带超时等待、带行编辑与 `&&` 的 shell、常用工具、类 vim 编辑器 | `fs/pipe.c` `lib/console.c` `src/user/bin/` `src/user/usr.bin/vim.c` | 36 `pipe` 37 `dup2` 38 `getcwd` 39 `consmode` 42 `cons_wait` | `test_7` 与脚本化按键 | — |
| [3 MLFQ 调度器](extensions/03-mlfq.md) | 4 级反馈队列、降级、睡眠保持级别、周期提升、IPI 抢占、`wfi` 空闲 | `proc/sched.c` `proc/proc.c` `trap/*.c` | 40 `schedstat` 41 `nice` | `test_8` | `SCHED=rr` |
| [4 系统信息与进程管理](extensions/04-proc-mgmt.md) | `uname` `free` `df` `ps` `kill` `uptime` `sleep` 命令；kill 的标记 + 可中断等待机制；空闲块/inode 计数；shell 后台任务 `&` 与 `jobs` | `proc/proc.c` `fs/bitmap.c` `syscall/sysfunc.c` `user/bin/sh.c` | 43 `uname` 44 `procinfo` 45 `statfs` 46 `kill` 47 `uptime` 48 `waitpid`，扩展 35 `memstat` | `test_9` | — |
| [5 Rust 模块（一）：构建接入](extensions/05-rust-build.md) | Rust `no_std` 静态库与 C 链接进同一个内核；双向调用、`kprintln!`、panic 转交 C；`--gc-sections` | `src/kernel/rust/` `Makefile` | — | 启动输出、panic 验证、完整回归 | `RUST=0`（同时没有网络） |
| [6 Rust 模块（二）：ELF 解析](extensions/06-rust-elf.md) | exec 的 ELF 校验与解析改用 Rust：边界检查读取、`checked_add`、不截断；C 只做 I/O 与页表；拒绝时打印原因 | `rust/src/elf.rs` `proc/exec.c` | — | `test_10`（18 个畸形 ELF 用例）、`cargo test` | `RUST=0`（同时没有网络） |
| [7 信号机制与 Ctrl-C](extensions/07-signal.md) | 信号的发送与投递、用户处理函数与 sigreturn、处理期间屏蔽、128+sig 退出码；进程组与控制台前台进程组，Ctrl-C 只中断前台任务 | `proc/signal.c` `lib/console.c` `trap/trap_user.c` `user/bin/sh.c` | 修改 46 `kill`，新增 49 `signal` 50 `sigreturn` 51 `setpgid` 52 `tcsetpgrp` | `test_11`、Ctrl-C 按键脚本 | — |
| [8 C 编译器 gcc](extensions/08-gcc.md) | 在 Astra 里编译 C 程序：预处理、语法分析、栈式代码生成、两遍汇编器、ELF 输出，去掉未用到的代码；`float` 与 `double`；磁盘上的头文件、libc 与数学库；`mkfs` 支持一级间接映射 | `src/user/gcc/` `src/user/sysroot/` `src/mkfs/mkfs.c` | — | `test_12`（汇编器）、`test_13`（694 项语言检查与错误用例）、`test_14`（与 GCC 编译结果对比）、`make gcc-asmcheck`、`make libm-check` | — |
| [9 文件系统日志](extensions/09-fs-log.md) | 事务与日志、带校验和的提交记录、位图块单独预留、延迟提交（写回）与 `update` 进程；断电实验与宿主机 `fsck`；lab7 测试调用只在 `TEST≠0` 时提供 | `fs/log.c` `fs/buffer.c` `fs/fs.c` `src/mkfs/fsck.c` `scripts/crashtest.sh` | 53 `sync` 54 `fsstat` 55 `crash`，23~34 改为只在 `TEST≠0` 时提供 | `test_15`、断电实验、`fsbench` | `FSLOG=0`、`CRASH=1` |
| [10 内存紧张时：不 panic 与缓冲区借页](extensions/10-oom.md) | 页表页申请失败时错误逐层传回：fork/exec/brk 返回 -1，缺页时只终止该进程；内核页或用户页不足时磁盘缓冲区交还页面，内核页不够时缓冲区借用空闲的用户页；修复栈增长失败后的重复映射 | `mem/kvm.c` `mem/pmem.c` `mem/uvm.c` `proc/proc.c` `fs/buffer.c` | — | `test_16` | `NO_BORROW=1` |
| [11 作业控制](extensions/11-job-control.md) | 停止状态与 `SIGSTOP/SIGTSTP/SIGTTIN/SIGCONT`；`waitpid` 报告停止；被停止打断的系统调用在继续后重新执行；Ctrl-Z；后台读控制台收到 `SIGTTIN`；停止的孤儿进程收到 `SIGHUP`；shell 的 `fg` `bg` `jobs` | `proc/signal.c` `proc/proc.c` `syscall/syscall.c` `lib/console.c` `user/bin/sh.c` | 扩展 48 `waitpid`（`WAIT_UNTRACED`） | `test_17`、`make jobtest`（按键） | — |
| [12 线程](extensions/12-threads.md) | 进程拆成共享的 `mm_t`/`files_t` 与线程；trapframe 槽位；线程组的退出与回收；地址空间加锁、拷贝时钉住页面、远程 TLB 刷新；futex、互斥锁、条件变量；信号、停止、fork、exec 作用于整个进程 | `mem/mm.c` `mem/uvm.c` `proc/thread.c` `proc/proc.c` `proc/signal.c` `user/lib/thread.c` | 56 `clone` 57 `thread_exit` 58 `thread_join` 59 `gettid` 60 `futex` | `test_18` | `NO_SHOOTDOWN=1` |
| [13 文件系统语义补全](extensions/13-fs-semantics.md) | 目录可以占多个块；打开时清空与追加写；原子改名 | `fs/dentry.c` `fs/fs.c` `fs/inode.c` `src/mkfs/` `user/bin/mv.c` | 61 `rename` | `test_19`、`test_20`、`test_21`、断电实验 | — |
| [14 引用说明](extensions/14-references.md) | 各拓展借鉴的资料与代码来源 | — | — | — | — |
| [15 网络](extensions/15-network.md) | virtio 网卡驱动；Rust 编写的协议栈（ARP、IPv4、ICMP、UDP、TCP）；套接字；域名查询；`ping` `nslookup` `tftp` `wget` `httpd` `nc` `ifconfig` | `net/virtio_net.c` `net/net.c` `rust/src/net/` `user/usr.bin/ping.c` | 63 `socket` 64 `sendto` 65 `recvfrom` 66 `netinfo` 67 `bind` 68 `connect` 69 `listen` 70 `accept` 71 `shutdown` | `test_22`、`make nettest`、`cargo test` | `NET=0`（没有网卡）、`RUST=0`（没有协议栈）、`PCAP=1`（抓包）、默认同号转发 TCP 8000–8079 |
| [16 Python 解释器](extensions/16-python.md) | 从零编写的 `/usr/bin/python`：字节码虚拟机、垃圾回收、任意精度整数、正确舍入的浮点数；用 Python 写的标准库 | `src/user/python/` `src/user/sysroot/usr/lib/python/` | — | `test_23`、`make python-check`（与 CPython 逐字节对比） | — |
| [17 浏览器编辑器](extensions/17-code.md) | `/usr/bin/code`：用宿主机的浏览器编辑 Astra 里的程序；语法高亮、自动补全、自动缩进 | `src/user/usr.bin/code.c` `src/user/lib/http.c` `src/user/sysroot/usr/share/code/` | — | `make codetest` | — |
| [18 伪终端与网页终端](extensions/18-pty-terminal.md) | 每个终端一份状态、伪终端主从两端、控制终端与挂断；WebSocket 服务端；自己编写的网页终端模拟器 | `lib/console.c` `lib/pty.c` `src/user/lib/wsterm.c` `src/user/sysroot/usr/share/code/term.js` | 72 `openpty` 73 `ttyctl` | `test_24`、`make codetest` | — |
| [19 编程助手](extensions/19-astracode.md) | `/usr/bin/astracode`：在终端里与 AI 对话，AI 可以读写文件、运行命令，操作前征求同意；宿主机上的 HTTPS 代理是没有 TLS 时的临时策略 | `src/user/usr.bin/astracode.c` `src/user/lib/json.c` `tools/astracode_proxy.py` | — | `make agenttest` | — |

章号按开发的先后排列。按主题查阅：

| 主题 | 章节 |
| --- | --- |
| 内存管理 | [1 写时复制与懒分配](extensions/01-cow-lazy.md)、[10 内存紧张时的处理](extensions/10-oom.md) |
| 进程、线程与调度 | [3 调度器](extensions/03-mlfq.md)、[4 进程管理](extensions/04-proc-mgmt.md)、[7 信号](extensions/07-signal.md)、[11 作业控制](extensions/11-job-control.md)、[12 线程](extensions/12-threads.md)、[18 伪终端](extensions/18-pty-terminal.md) |
| 文件系统 | [9 日志](extensions/09-fs-log.md)、[13 语义补全](extensions/13-fs-semantics.md)（缓冲区借页见 [10.5 节](extensions/10-oom.md)） |
| 网络 | [15 网络](extensions/15-network.md) |
| 用户态环境 | [2 管道与 shell](extensions/02-pipe-shell.md)、[8 C 编译器](extensions/08-gcc.md)、[16 Python 解释器](extensions/16-python.md)、[17 浏览器编辑器](extensions/17-code.md)、[18 网页终端](extensions/18-pty-terminal.md)、[19 编程助手](extensions/19-astracode.md) |
| Rust | [5 构建接入](extensions/05-rust-build.md)、[6 ELF 解析](extensions/06-rust-elf.md)、[15 网络协议栈](extensions/15-network.md) |

对照开关是编译选项（全部参数与默认值见 [make.md](make.md)），切换前需要 `make clean`，例如 `make clean && make run PROG=test_8 SCHED=rr`。

## 许可

文档（本目录与项目根目录的 README）使用 CC-BY-SA 4.0。
