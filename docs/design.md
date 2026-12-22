# 设计说明：基础版本、增量贡献、引用来源与 AI 工具

> [文档索引](README.md)

本文集中说明比赛要求披露的内容：哪些是基础版本、哪些是本项目的增量贡献、借鉴了哪些来源、如何使用了 AI 工具。
各部分的设计细节与测试数据分别见 [labs.md](labs.md)（lab1~lab9）与 [extensions/](README.md#拓展改造)（拓展一~拓展十三、拓展十五~拓展十九，每章一个文件）；模块之间的整体关系见 [architecture.md](architecture.md)；整体思路、重点与创新点、功能与性能测试的汇总见 [highlights.md](highlights.md)；教学用法见 [teaching.md](teaching.md)。

## 1 基础版本

- **基础版本**是 git tag `base-lab9`：依据华东师范大学操作系统课程（ECNU-OSLAB-2026）9 次实验要求实现的小型内核。
- 内容包括：机器启动、物理/虚拟内存、中断与时钟、多进程与调度、系统调用、virtio 磁盘、块缓冲、inode/目录、文件与设备、exec、控制台。
- 各阶段的功能与验证结果见 [labs.md](labs.md)。课程框架提供的部分见第 3 节。

## 2 增量贡献

`base-lab9` 之后的全部提交都是增量贡献（`git log base-lab9..main`），按阶段分为两部分。
其中 `24365da`、`c0315f9`、`36d8570` 三个提交例外：它们是 `main` 上早期的 lab0 文档，合并分支时只保留了历史，不属于增量贡献。

### 2.1 代码审查与优化

- **健壮性**：用户程序传入的任何参数都不能让内核 panic。
  - 物理内存耗尽时，`mmap / brk / fork / exec` 返回错误，并回滚已经做好的映射；
  - `mmap_region` 节点仓库耗尽时返回错误；
  - 未知的系统调用号返回 -1；
  - 堆不能收缩到程序映像以下；
  - 自旋锁重复获取或误释放直接 panic，以便定位问题。
- **性能**：
  - buffer 缓存增加按块号查找的哈希表，LRU 链表只负责淘汰；
  - `memset / memmove` 在地址对齐时按 8 字节批量处理；
  - `N_INODE` 扩大到 256。
- **测试**：`test_5` 覆盖错误路径与内存边界，审查阶段为 37 项检查。
- **比赛提交前的第二轮审查**（拓展十二之后）又发现并修正了两处文件系统的边界问题，`test_5` 增加到 46 项：
  - 进程的工作目录被删除后（目录 inode 仍被引用），还能在其中创建文件、目录和链接；新文件没有任何目录项指向它，成为永远无法回收的孤儿 inode。现在父目录 `nlink == 0` 时拒绝，与 Linux 返回 `ENOENT` 一致；
  - 路径中超过 59 字节的名字被截断后照常使用（两个不同的长名字会指向同一个文件）。现在直接失败，与 Linux 返回 `ENAMETOOLONG` 一致。
  - 两处都先写测试、在修正前的内核上确认失败（4 项 FAIL），修正后通过。
- **第三轮审查**（2026-12-13）修正了 5 项缺陷，`test_5`（增加到 47 项）、`test_13`（`c_libc.c`）和 `test_18` 增加相应检查。每项都先写测试，在修正前的代码上确认失败：

  | 问题 | 修正前实测 | 修正 |
  | --- | --- | --- |
  | `pipe` 失败回滚时另一个线程正在 `close` 这两个 fd | `panic! file_close: ref underflow` | 额外持有引用，只清理仍指向本次管道的 fd |
  | `dup` 先放进 fd 表、后加引用计数，期间另一个线程 `close` | `panic! file_dup: ref is zero` | 先加引用，再分配 fd |
  | `rename(x, x)`、`mv x //x` 把文件删掉；`rename` 的源不存在时删掉目标 | 文件丢失 | 动目标之前先确认源存在、且与目标不是同一个文件 |
  | `fork` 复制页表与复制内存记录之间放开了地址空间锁 | 300 次 `fork` 中 87 次子进程重新映射到旧内容 | 两步在同一次持锁内完成 |
  | C 库写 `stderr` 逐字节 `write`，内核给每次 `write` 加 `ERROR: ` 前缀 | 输出变成 `ERROR: vERROR: a…` | `fprintf`、`fwrite` 一次写出 |

  这时 `rename` 仍然是 `unlink`、`link`、`unlink` 三步，不是原子的；后来改为一个系统调用（[拓展十三](extensions/13-fs-semantics.md)）。
- **第四轮审查**（2026-12-15）修正了进程管理的 3 项缺陷，`test_11` 增加 7 项检查、`test_8` 增加 2 项，同样先在修正前的内核上确认失败。它们都是已有机制的错误，没有增加新功能，所以不另开一章，细节写在对应的章节里：

  | 问题 | 修正前实测 | 修正 | 说明 |
  | --- | --- | --- | --- |
  | 信号恰好落在"检查信号"与"睡下"之间时只标记、不唤醒，`SIGKILL` 也杀不掉进程 | 3 次运行都出现，最早第 1 轮、最晚第 1714 轮 | 可中断的睡眠 `proc_sleep_intr`，在进程锁内检查信号再睡下 | [7.12 节](extensions/07-signal.md) |
  | 进程切换、信号投递不保存浮点寄存器 | 4 个进程的浮点寄存器全部被别的进程改写 | 按 `sstatus.FS` 按需保存与恢复，sigframe 包含浮点寄存器 | [architecture.md 5.1 节](architecture.md#51-浮点现场)、[7.12 节](extensions/07-signal.md) |
  | 每次唤醒都刷新 MLFQ 时间片，在用完之前睡眠就能永远留在 0 级 | 10 秒内各得 77 滴答，一直计算的进程各得 23 | 同一级内累计用时；被抢占的进程回到队头用完剩下的时间片 | [3.12 节](extensions/03-mlfq.md) |
- **第四轮审查之后的三项小改进**（2026-12-15）：
  - 睡眠锁记录等待者，没有人在等时释放不再扫描进程表。`fsbench` 修改前后各运行 3 次，读写盘次数不变：

    | 项目 | 修改前 | 修改后 |
    | --- | --- | --- |
    | 以 4KB 为单位写 1MB 文件 | 87~92 ms | 76~79 ms |
    | 创建 100 个小文件 | 57~60 ms | 41~43 ms |
    | 删除它们 | 21~22 ms | 9 ms |
    | `gcc /home/demo/sort.c` | 166~174 ms | 163~177 ms |
    | 8MB 文件从头读两遍 | 162~169 ms | 74~78 ms |

    每读写一个磁盘块都要获取、释放 inode 和 buffer 的睡眠锁，而原来每次释放都给 32 个进程逐个加锁检查。编译一项的时间主要花在用户态，没有明显变化。
  - panic 停下所有核并打印调用栈，修正持有 `printf` 锁时 panic 会无限递归的问题（[architecture.md 第 7 节](architecture.md#7-出错时panic-与调用栈)，`make panictest`）。
  - 写入新代码后执行 `fence.i`（[architecture.md 第 5.2 节](architecture.md#52-指令缓存)）。
- **第五轮审查**（2026-12-22，提交前）修正了 7 项缺陷。`test_5` 增加到 54 项，`make agenttest` 增加到 67 项，新增的检查都在修正前的代码上确认失败：

  | 问题 | 修正前实测 | 修正 |
  | --- | --- | --- |
  | 工作目录和它的父目录都被删除后，`getcwd`（显示提示符就会调用）沿 `..` 走到已经释放的 inode | `panic! dentry_search_2: not dir!`，在 shell 里用 `mkdir`、`cd`、`rm` 就能触发 | 已删除的目录没有路径，`getcwd` 返回 -1 |
  | 同样的状态下打开 `..` 再关闭，inode 被释放第二次 | `panic! bitmap_clear: bit not allocated` | 已删除的目录里不再能打开 `..` |
  | 硬链接数是 16 位，建 65535 个链接后溢出成 0，文件在还有名字时被删除 | 同上 | 一个文件最多 1000 个硬链接 |
  | 写文件时用户地址不可读，已经分配的数据块没有归还 | 20 次后 `fsck` 报告泄漏 20 块 | 先确认地址可读，再分配 |
  | `astracode` 运行命令时多按了一次 `y`，下一条命令按 `n` 仍会执行 | 命令被执行 | 只认询问之后的最后一个按键 |
  | `run_command` 的命令被 Ctrl-Z 停止后当作成功；其中的 `sh < 文件` 超时后不会结束 | 返回退出码 0；`ps` 中仍有 `sh` 和 `sleep` | 批量执行时忽略 Ctrl-Z；标准输入是文件时 `sh` 不再自成进程组 |
  | `BASE_URL` 漏写 `https://` 时，代理没有读完请求就关闭连接 | 只显示连接断开 | 读完再回答，显示原因 |
- **清理**：去掉遗留的调试输出和过时的注释。

### 2.2 拓展改造

| 拓展 | 内容 | 测试 |
| --- | --- | --- |
| [一 写时复制与懒分配](extensions/01-cow-lazy.md) | fork 不复制数据页；堆、mmap、栈按需分配；统一的缺页处理 | `test_6` |
| [二 管道与 shell](extensions/02-pipe-shell.md) | 管道、重定向、控制台原始模式；带行编辑、Tab 补全与 `&&` 的 shell；`cat` `grep` `wc` `cp` `mv` 等工具与类 vim 编辑器 | `test_7`、按键脚本 |
| [三 MLFQ 调度器](extensions/03-mlfq.md) | 4 级反馈队列、降级、睡眠保持级别、周期提升、IPI 抢占、`wfi` 空闲；`SCHED=rr` 可回到轮转调度 | `test_8` |
| [四 系统信息与进程管理](extensions/04-proc-mgmt.md) | `uname` `free` `df` `ps` `kill` `uptime` `sleep` 命令；shell 后台任务 `&` 与 `jobs`、`waitpid` | `test_9` |
| [五 Rust 模块接入](extensions/05-rust-build.md) | Rust `no_std` 静态库与 C 链接进同一个内核；双向调用、输出与 panic 桥接；`RUST=0` 可退回纯 C | 启动与完整回归 |
| [六 Rust ELF 解析](extensions/06-rust-elf.md) | exec 的 ELF 校验与解析用 Rust 重写：边界检查、溢出检查、不截断。Rust 版能正确拒绝基础版本处理不当的 7 类畸形文件；C 侧同时修复了"截断的可执行文件让内核 panic"与偏移被截断成 32 位的问题 | `test_10`（18 个畸形 ELF 用例） |
| [七 信号机制与 Ctrl-C](extensions/07-signal.md) | 信号的发送与投递、用户处理函数与 sigreturn；进程组与控制台前台进程组，Ctrl-C 只中断前台任务 | `test_11`、按键脚本 |
| [八 C 编译器 gcc](extensions/08-gcc.md) | 自行编写的 `/usr/bin/gcc`：预处理器、递归下降语法分析、栈式代码生成、与 GNU as 逐字节一致的两遍汇编器、ELF 输出、去掉没用到的代码；支持 `float`、`double`，按 psABI 传参；磁盘上的头文件、约 2200 行的 C 库和数学库；`mkfs` 支持一级间接映射。用户可以在 Astra 里用 vim 编写、用 gcc 编译并运行 C 程序 | `test_12` ~ `test_14`（`test_14` 把 11 个示例程序与宿主机 GCC 编译的版本对比输出） |
| [九 文件系统日志](extensions/09-fs-log.md) | 事务与日志：提交记录带校验和（4KB 的块写入不是原子的）、位图块在日志里单独预留（删除大文件不会撑爆日志）、延迟提交与 `update` 进程（写回）；`CRASH=1` 断电注入、宿主机 `fsck`、自动化断电实验脚本。顺带把 lab7 的测试系统调用限制在 `TEST≠0` 的构建中 | `test_15`、`scripts/crashtest.sh`、`fsbench` |
| [十 内存紧张时：不 panic 与缓冲区借页](extensions/10-oom.md) | 原来页表页（内核页）耗尽时内核 panic，普通用户程序就能触发。现在 `vm_mappages` 可以失败并撤销，错误逐层传回 fork/exec/brk/缺页；内核页或用户页耗尽时磁盘缓冲区交还不活跃的页面（回收函数由 fs 注册给 mem），内核页不够时缓冲区向用户区借页；顺带修复栈增长中途失败后的重复映射 | `test_16` |
| [十一 作业控制](extensions/11-job-control.md) | 进程新增 STOPPED 状态与停止/继续信号；`waitpid(WAIT_UNTRACED)` 报告停止；进程在等待中被 Ctrl-Z 停止时，继续之后重新执行系统调用（把 pc 退回到 `ecall`），而不是返回"读到 0 字节"；后台进程读控制台收到 `SIGTTIN`；停止的孤儿进程收到 `SIGHUP`。shell 支持 Ctrl-Z、`fg`、`bg`、`jobs` | `test_17`、`make jobtest` |
| [十二 线程](extensions/12-threads.md) | 把进程拆成共享资源（引用计数的 `mm_t`、`files_t`）与执行流；每个线程一个 trapframe 槽位，trampoline 不变；`clone/thread_exit/thread_join/gettid`，exit 与致命信号结束整个进程；地址空间加锁、拷贝用户数据时钉住页面、撤销映射后通过 SBI 刷新其他核的 TLB（有对照实验）；futex 与用户态互斥锁、条件变量；信号、停止、fork、exec 的多线程语义 | `test_18` |
| [十三 文件系统语义补全](extensions/13-fs-semantics.md) | 目录可以占多个块；`O_TRUNC`、`O_APPEND`；原子的 `rename`（一个日志事务内完成，名字空间锁避免死锁） | `test_19` ~ `test_21`、断电实验 |
| [十五 网络](extensions/15-network.md) | virtio 网卡驱动；Rust 编写的协议栈（ARP、IPv4、ICMP、UDP、TCP），不依赖硬件、可以在宿主机上测试；套接字以打开文件的形式提供；域名查询；`make run` 默认把宿主机 127.0.0.1 的 8000~8079 端口同号转发给 Astra；`ping` `nslookup` `tftp` `wget` `httpd` `nc` `ifconfig` | `test_22`、`make nettest`、`cargo test` |
| [十六 Python 解释器](extensions/16-python.md) | 从零编写的 `/usr/bin/python`：语法分析、字节码虚拟机、保守式垃圾回收、任意精度整数、正确舍入的浮点数与数学函数、用 Python 写的标准库；同一份源码可以在宿主机上与 CPython 对比 | `test_23`、`make python-check` |
| [十七 浏览器编辑器](extensions/17-code.md) | `/usr/bin/code` 和它的编辑页面：在浏览器里编辑 Astra 的文件，启动时可以指定工作目录，只能修改目录内的内容；活动栏、深浅主题、可调宽度的布局与图标都是自己编写的；保存使用原子改名与校验和；与 `httpd` 共用 `http.c` | `make codetest` |
| [十八 伪终端与网页终端](extensions/18-pty-terminal.md) | 终端状态改为每个终端一份，增加伪终端与控制终端，挂断时发 `SIGHUP`；`code` 增加 WebSocket 终端，页面里的终端模拟器自己编写；`vim` 按窗口大小显示 | `test_24`、`make codetest` |
| [十九 编程助手](extensions/19-astracode.md) | `/usr/bin/astracode`：终端里的 AI 编程助手，对话循环、文件与命令工具、JSON 处理和支持中文的输入界面都是自己编写的；修改文件和运行命令前征求同意，也可以切换为自动同意；`sh -s` 非交互模式；宿主机代理负责 HTTPS | `make agenttest` |
| [自动化测试与 CI](testing.md) | `make test / labtest / crashtest / jobtest` 一条命令完成回归、lab 测试的标准输出比对、断电实验与按键测试；GitHub Actions 在每次推送时运行；借此发现并修复了 virtio 中断处理丢失完成通知的竞争 | GitHub Actions |

各拓展的设计与测试数据见 [extensions/](README.md#拓展改造) 下的第 1~13、15~19 章，汇总见 [highlights.md](highlights.md)。

### 2.3 回归测试

每次较大的改动之后跑一轮完整回归。现在这些步骤都由脚本完成（`make test`、`make labtest`、`make crashtest`、`make jobtest`、`make panictest`、`make nettest`、`make codetest`、`make agenttest`，见 [testing.md](testing.md)），并在 GitHub Actions 上随每次推送自动运行：

- `test_1` ~ `test_24` 在默认、`RUST=0`、`FSLOG=0` 三种构建下全部通过。例外有两个：`RUST=0` 没有网络协议栈，跳过 `test_22`；`RUST=0` 下的 `test_10`：有 6 个 FAIL，这是 C 解析器不做的格式检查，属于预期结果，见[第 6 章](extensions/06-rust-elf.md)。
- lab7/lab8 的测试 `TEST=1~7` 的输出与保存的标准输出一致，标准输出与加日志之前的版本一致。
- 自动化之后的第一轮回归发现了 virtio 驱动中断处理的一个竞争，已修复，见 [testing.md 第 4 节](testing.md)。

每次运行的耗时和测试发现的问题记录在 [testing.md](testing.md)。

## 3 引用来源与授权

| 来源 | 用途 | 授权 |
| --- | --- | --- |
| ECNU-OSLAB-2026 课程框架（教师提供的实验仓库，lab1~lab9） | 74 个源码文件：目录结构、头文件与数据结构定义、汇编（启动、trampoline、上下文切换）、`virtio.c`、`sdio.c`、`mkfs`、`console.c`、`device.c` 中的读写函数、`exec.c` 中的 `load_segment / prepare_heap / prepare_stack`、用户态 `help.c / syscall.c / test_1~4.c` 与链接脚本；逐个文件见 3.2 节 | **GPL v2**。本项目在其基础上开发，因此整体以 GPL v2 发布（见 `LICENSE`） |
| MIT xv6 | 整体架构思想（trampoline/trapframe、睡眠锁、buffer cache、inode 层次、管道等，课程框架本身沿用了这些设计）；文件系统日志的基本做法（拓展九：`begin_op/end_op`、`log_write`、"写日志 → 写提交记录 → 写回 → 清空"、启动时重放） | MIT License，与 GPL v2 兼容 |
| Ailen 的 VisionFive2 SD 卡驱动（`github.com/os-module/visionfive2-sd`） | 课程框架中的 `sdio.c` 参考了它（框架自带的说明）；本项目只在 QEMU 上运行，这个驱动原样保留，没有验证 | 见原仓库 |
| 《Operating Systems: Three Easy Pieces》第 8 章 | MLFQ 调度的规则（拓展三） | 教材思想，代码自行编写 |
| Unix/POSIX 与 Linux 公开文档 | 信号、进程组与前台进程组（拓展七）；作业控制（拓展十一）；线程组、`clone`、`futex`、`mm_struct/files_struct` 的拆分思路（拓展十二）；`rename`、`O_TRUNC`、`O_APPEND` 的语义（拓展十三） | 公开文档，代码自行编写 |
| Ulrich Drepper《Futexes Are Tricky》 | 用户态互斥锁的 mutex2 算法（拓展十二） | 论文中的算法，代码自行编写 |
| RISC-V SBI 规范 | IPI 与远程 TLB 刷新（RFENCE 扩展）的调用接口（拓展三、拓展十二） | 公开规范 |
| Rust 工具链与 `core` 库 | 编译 `src/kernel/rust`；内核中链接了 `core` 的格式化等代码 | MIT / Apache-2.0 双许可 |
| chibicc（Rui Ueyama） | C 编译器（拓展八）的设计思路：预处理 token 与 hideset 宏展开、递归下降分析与 AST、栈式代码生成、初始化器的处理方式 | MIT License，代码自行编写 |
| RISC-V 指令集手册、RISC-V ELF psABI、System V ELF 规范 | 汇编器的指令编码、调用约定、ELF 文件格式；ELF 校验（拓展六） | 公开规范 |
| K&R《The C Programming Language》8.7 节 | C 库 `malloc` 的空闲链表算法（重新实现） | 书中算法 |
| 网络相关 RFC、virtio 1.1 规范 | 网络协议栈与网卡驱动（拓展十五） | 公开规范，代码自行编写 |
| Python 3.10 语言与标准库文档 | Python 解释器的行为（拓展十六），以 CPython 3.10 的输出为准 | 公开文档，代码自行编写 |
| RFC 9110、VS Code 的 Dark Modern 外观 | `ETag`/`If-Match` 的用法；编辑页面的配色与布局风格（拓展十七） | 只参考外观与语义，没有使用其代码或图标 |
| RFC 6455、RFC 3174、ECMA-48 与 xterm 控制序列、pty(7) | WebSocket、SHA-1、转义序列与伪终端语义（拓展十八） | 公开规范，代码自行编写 |
| DeepSeek 与 OpenAI 的 Chat Completions 文档、RFC 8259、Claude Code 的命令行界面 | 模型接口、JSON 语法；编程助手的界面风格（拓展十九） | 公开文档；只参考外观，没有使用其代码 |

- 每一项具体借鉴了什么，见[第 14 章"引用说明"](extensions/14-references.md)。

### 3.1 源码中的标注

每个源码文件（`.c`、`.h`、`.S`、`.rs`、链接脚本，共 193 个；不含 `src/user/sysroot/` 中给 Astra 自带编译器使用的 C 库与示例）开头都有一段"来源"说明，分三种：

| 种类 | 文件头写法 | 文件 |
| --- | --- | --- |
| 课程框架，基本保持原样 | `来源: ECNU-OSLAB-2026 课程框架（labN 引入），GPL v2。本项目基本保持原样。` | 下表中与框架相同的行 ≥ 90% 的文件；`test_1~4.c` 注明"教师提供的测试程序，原样保留" |
| 课程框架，由本项目完成与拓展 | `来源: ECNU-OSLAB-2026 课程框架（labN 引入），GPL v2。框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。` | 其余框架文件 |
| 本项目原创 | `来源: 本项目原创，<所属拓展>。GPL v2。参考: <借鉴的资料>。` | 框架中没有的 119 个文件：新增的内核文件（`log.c`、`pipe.c`、`selftest.c`、`mm.c`、`sched.c`、`signal.c`、`pty.c`、`thread.c`、`fpu.S`、`panic.c`、`net/`）、`rust/`、`fsck.c`、用户态工具、`gcc/`、`python/`、`test_5` ~ `test_24` |

设计上沿用 MIT xv6 的文件（`trampoline.S`、`swtch.S`、`spinlock.c`、`sleeplock.c`、`virtio.c`）以及 `sdio.c`，在文件头另外注明。`src/user/sysroot/` 下的头文件、C 库与示例程序全部为本项目原创（拓展八）。`Makefile`、`common.mk`、`registers.xml` 来自课程框架，文件头已注明；`Makefile` 增加了 Rust 链接、回归测试、对照开关等目标，并按内容拆分到 `mk/` 下的几个文件。`scripts/`、`asmcheck.sh`、`floatcheck.sh`、CI 配置与 Rust 的三个配置文件为本项目原创，同样在文件头注明。

### 3.2 课程框架文件逐个对照

方法：对每个框架文件，取它在教师仓库中最后出现的版本（lab9），统计 Astra 现有文件里（去掉文件头的来源说明，去掉空白后长度大于 3 的行）有多少行在框架版本中原样出现。`buffer.c` 对照框架中的 `buf.c`。统计于 2026-12-13；目录改为多块后，`dentry.c`、`inode.c`、`fs/method.h`、`mkfs.c` 以及本次增加打开标志改到的行于 2026-12-14 重算；增加 `rename` 和第四轮审查及之后改到的行于 2026-12-16 重算；全表于 2026-12-16 网页终端等改动完成后又核对一遍，`console.c` 为支持伪终端重写，与框架相同的行从 51% 降到 20%；2026-12-22 用脚本重新统计全表，只有 `proc/type.h` 一项不同（52% 改为 54%）。

| 文件 | 引入 | 有效行数 | 与框架相同的行 |
| --- | --- | --- | --- |
| `kernel.ld` | lab1 | 48 | 100% |
| `src/kernel/arch/method.h` | lab1 | 118 | 93% |
| `src/kernel/arch/mod.h` | lab1 | 3 | 100% |
| `src/kernel/arch/type.h` | lab1 | 65 | 89% |
| `src/kernel/boot/entry.S` | lab1 | 57 | 100% |
| `src/kernel/boot/start.c` | lab1 | 15 | 46% |
| `src/kernel/lib/cpu.c` | lab1 | 11 | 100% |
| `src/kernel/lib/method.h` | lab1 | 51 | 45% |
| `src/kernel/lib/mod.h` | lab1 | 5 | 100% |
| `src/kernel/lib/print.c` | lab1 | 95 | 41% |
| `src/kernel/lib/type.h` | lab1 | 78 | 64% |
| `src/kernel/lib/uart.c` | lab1 | 48 | 93% |
| `src/kernel/lock/method.h` | lab1 | 13 | 100% |
| `src/kernel/lock/mod.h` | lab1 | 6 | 83% |
| `src/kernel/lock/spinlock.c` | lab1 | 48 | 60% |
| `src/kernel/lock/type.h` | lab1 | 16 | 93% |
| `src/kernel/main.c` | lab1 | 52 | 71% |
| `src/kernel/arch/sbi.c` | lab2 | 46 | 82% |
| `src/kernel/lib/utils.c` | lab2 | 64 | 32% |
| `src/kernel/mem/kvm.c` | lab2 | 152 | 34% |
| `src/kernel/mem/method.h` | lab2 | 53 | 41% |
| `src/kernel/mem/mod.h` | lab2 | 7 | 85% |
| `src/kernel/mem/pmem.c` | lab2 | 187 | 9% |
| `src/kernel/mem/type.h` | lab2 | 149 | 81% |
| `src/kernel/trap/method.h` | lab2 | 21 | 100% |
| `src/kernel/trap/mod.h` | lab2 | 11 | 81% |
| `src/kernel/trap/type.h` | lab2 | 33 | 100% |
| `src/kernel/trap/plic.c` | lab3 | 33 | 45% |
| `src/kernel/trap/timer.c` | lab3 | 42 | 45% |
| `src/kernel/trap/trap.S` | lab3 | 81 | 97% |
| `src/kernel/trap/trap_kernel.c` | lab3 | 132 | 65% |
| `src/kernel/proc/method.h` | lab4 | 63 | 20% |
| `src/kernel/proc/mod.h` | lab4 | 7 | 71% |
| `src/kernel/proc/proc.c` | lab4 | 776 | 8% |
| `src/kernel/proc/swtch.S` | lab4 | 34 | 100% |
| `src/kernel/proc/type.h` | lab4 | 260 | 54% |
| `src/kernel/trap/trampoline.S` | lab4 | 112 | 100% |
| `src/kernel/trap/trap_user.c` | lab4 | 112 | 14% |
| `src/user/initcode.c` | lab4 | 171 | 10% |
| `src/user/lib/sys.h` | lab4 | 24 | 100% |
| `src/user/lib/syscall_arch.h` | lab4 | 56 | 100% |
| `src/user/lib/syscall_num.h` | lab4 | 73 | 30% |
| `user.ld` | lab4 | 28 | 100% |
| `src/kernel/mem/mmap.c` | lab5 | 44 | 61% |
| `src/kernel/mem/uvm.c` | lab5 | 561 | 11% |
| `src/kernel/syscall/method.h` | lab5 | 83 | 33% |
| `src/kernel/syscall/mod.h` | lab5 | 8 | 75% |
| `src/kernel/syscall/syscall.c` | lab5 | 191 | 32% |
| `src/kernel/syscall/sysfunc.c` | lab5 | 942 | 17% |
| `src/kernel/syscall/type.h` | lab5 | 115 | 23% |
| `src/kernel/lock/sleeplock.c` | lab6 | 39 | 20% |
| `src/kernel/fs/bitmap.c` | lab7 | 138 | 42% |
| `src/kernel/fs/buffer.c` | lab7 | 259 | 27% |
| `src/kernel/fs/fs.c` | lab7 | 282 | 12% |
| `src/kernel/fs/method.h` | lab7 | 94 | 69% |
| `src/kernel/fs/mod.h` | lab7 | 4 | 100% |
| `src/kernel/fs/sdio.c` | lab7 | 355 | 100% |
| `src/kernel/fs/type.h` | lab7 | 452 | 81% |
| `src/kernel/fs/virtio.c` | lab7 | 206 | 81% |
| `src/mkfs/mkfs.c` | lab7 | 347 | 51% |
| `src/mkfs/mkfs.h` | lab7 | 111 | 69% |
| `src/kernel/fs/dentry.c` | lab8 | 523 | 19% |
| `src/kernel/fs/inode.c` | lab8 | 338 | 29% |
| `src/kernel/fs/device.c` | lab9 | 123 | 47% |
| `src/kernel/lib/console.c` | lab9 | 253 | 20% |
| `src/kernel/proc/exec.c` | lab9 | 237 | 34% |
| `src/user/lib/help.c` | lab9 | 177 | 60% |
| `src/user/lib/help.h` | lab9 | 266 | 31% |
| `src/user/lib/syscall.c` | lab9 | 203 | 45% |
| `src/user/test/test_1.c` | lab9 | 19 | 100% |
| `src/user/test/test_2.c` | lab9 | 45 | 100% |
| `src/user/test/test_3.c` | lab9 | 54 | 100% |
| `src/user/test/test_4.c` | lab9 | 48 | 100% |
| `user_test.ld` | lab9 | 22 | 100% |


## 4 AI 工具使用说明

### 4.1 工具与分工

- **工具**：
  - Claude Code（Anthropic 的命令行/桌面编码助手），在作者的开发环境中协助作者阅读代码、修改文件、运行编译与 QEMU 测试，用于除下一条以外的各阶段；
  - Codex（OpenAI 的编码助手），用于网页终端之后的端口转发与网页编辑器改进（见 4.2 节）。
- **分工**：
  - **作者**：确定每一阶段做什么、拓展的方向与取舍；审查 AI 的方案和结果；在 QEMU 中实际使用并反馈问题；决定提交、推送与许可证等事项。
  - **AI**：在作者确定的方向内完成设计细节、编码、测试与文档初稿，并负责运行验证。
- **约束**：开发过程遵循仓库中的 `CLAUDE.md`，主要有以下几条：
  - 只在比赛分支工作（开发期间是 `contest`，2026-12-22 并入 `main`），不修改 lab 分支；
  - 每个阶段完成后停下等作者确认；
  - commit 信息用中文；
  - 推送前征得作者同意；
  - 文档中的验证结果只写真实运行的输出。

### 4.2 各阶段的使用情况

- **基础版本阶段（lab7~lab9）**：
  - 阅读教师的实验说明，整合 lab7~lab9 的代码；
  - 实现 buffer、bitmap、inode、dentry、文件层、设备文件、exec、系统调用等模块；
  - 编写测试程序与文档初稿。
- **代码审查与优化阶段**：
  - 审查代码，找出可能让内核 panic 的路径并修复；
  - 实现缓存哈希表等优化，编写 `test_5`。
- **拓展阶段**：拓展方向由作者与 AI 讨论后，由作者确定。例如：
  - C 编译器：命令名用 gcc、`int` 为 32 位、头文件和 libc 放在磁盘上、不移植现成编译器；
  - 线程：按 Linux 的方式把进程拆成共享资源与执行流，分六步实施；
  - 发现时间片记账问题之后，选择"按实际运行时间记账"，而不是放宽测试。

  以上都是作者的决定。在此基础上，AI 协助作者完成了以下工作（拓展十三、十五列在后面的“提交前的检查阶段”）：
  - 设计并实现各拓展的代码与测试：`test_6` ~ `test_24`、按键脚本测试、`cargo test` 单元测试；
  - 拓展一~四：写时复制与懒分配、管道与 shell 及用户工具、MLFQ 调度器、系统信息与进程管理命令；
  - 拓展五、六：Rust 模块的构建接入（crate 配置、FFI 约定、`kprintln!`、panic 桥接、Makefile 改造）；分析基础版本 ELF 加载的缺陷，实现 Rust 的 ELF 校验模块，在 Rust 与 C 两种构建下实测对比；
  - 拓展七：内核 `signal.c`，以及控制台、shell、`kill`、`ps` 的改造；
  - 拓展八：C 编译器的全部模块（汇编器、预处理器、语法分析、代码生成、ELF 输出、C 库与头文件），以及 `mkfs` 的间接映射与示例程序。验证方式：用 GNU as 交叉验证汇编器，用宿主机原生 GCC 验证测试的预期值，用宿主机 riscv64 GCC 编译参照版本做对比测试；之后按作者确定的方案增加浮点数（不做 `long double` 和 `_Complex`，数学函数单独放在 `libm.c`），用 GNU GCC 和 glibc 做随机对比；
  - 拓展九：日志层 `log.c`、断电注入、宿主机 `fsck`、断电实验脚本与 `fsbench`；
  - 拓展十：页表页分配失败的逐层回滚、磁盘缓冲区的页面回收与向用户区借页；
  - 拓展十一：停止状态、系统调用重新执行、`SIGTTIN` 与孤儿进程处理，shell 的 `fg/bg/jobs`；
  - 拓展十二：`mm_t/files_t` 的拆分、`clone` 与线程组的退出、地址空间加锁与 TLB 刷新、futex 与用户态同步库，以及 `NO_SHOOTDOWN` 对照实验；
  - 拓展十六：Python 解释器的全部模块、标准库与测试程序。验证方式：以宿主机的 CPython 3.10 为标准逐字节比较输出，并做随机运算对比与变异测试；
  - 拓展十七：浏览器编辑器的服务端、编辑页面与测试。作者提出用浏览器代替图形界面，并要求单独做成一个程序、不使用现成的编辑器组件；
  - 拓展十八：伪终端、网页终端的服务端与终端模拟器、测试程序与本章文档。作者提出功能要求、安全要求和测试方法，AI 先给出方案（终端状态的拆分、系统调用接口、用 WebSocket 传输），作者确认后实现；
  - 自动化测试脚本与 GitHub Actions 配置；
  - 在 QEMU 中启动并运行完整回归，编写各章文档初稿。
- **端口转发与网页编辑器改进阶段**（使用 Codex，对应提交 `7ea54fb`~`33da644`）：
  - 端口转发改为默认把宿主机 127.0.0.1 的 8000~8079 同号转发，`httpd`、`code` 改用 8000、8001；
  - `code` 支持指定工作目录，只能修改目录内的内容，网页终端从该目录启动；
  - 编辑页面按 VS Code Dark Modern 风格重做布局、配色与图标；
  - 相应的测试与文档，并用 Windows 上的 Chrome 实际操作验证页面。
- **提交前的检查阶段**：
  - AI 逐个文件对照教师仓库，统计与课程框架相同的行（第 3.2 节），发现课程框架以 GPL v2 发布而本项目原先声明 MIT。作者决定改为 GPL v2；
  - AI 给当时的全部 138 个源码文件加上来源说明；
  - AI 按子系统审查代码，修正了 2 个文件系统问题（第 2.1 节）和 2 个依赖调度时机的测试。
  - 第三轮审查中 AI 找出缺陷并在 QEMU 中复现，作者确定修复顺序、优先级和验证方法，AI 按此实现（第 2.1 节）；
  - 之后按作者确定的清单，AI 扩大磁盘缓冲区并让它借用空闲的用户页（第 10 章），给 shell 加上 `&&`（第 2 章），并对照代码核对全部文档；
  - 拓展十三：目录改为多块、`O_TRUNC` / `O_APPEND`、原子的 `rename`，各自先写测试、在修改前的实现上确认失败。
  - 拓展十五：virtio 网卡驱动、Rust 协议栈与单元测试、套接字系统调用、域名查询、`ping`、`nslookup`、`tftp`、`wget`、`httpd`、`nc`、`ifconfig`。
  - 第四轮审查中 AI 通读内核代码，找出 3 项进程管理的缺陷并在 QEMU 中复现；作者决定先修这 3 项，AI 实现修正与测试并更新文档（第 2.1 节）。
  - 作者确定磁盘目录布局与演示的场景、命令和形式，AI 据此整理目录、拆分 Makefile、编写演示脚本 `scripts/demo.py` 与 [demo.md](demo.md) 初稿，截图由作者完成。
- **编程助手阶段**（拓展十九，使用 Claude Code）：
  - 作者提出增加 AI 编程助手，确定程序名、文件位置、配置文件的形式（仿照 `.env` 与 `.env.example`）、对话记录不做压缩、保留运行命令的工具，以及界面参考 Claude Code；试用后提出增加自动同意的模式，并完成截图；
  - AI 核实可行性并提出由宿主机代理转为 HTTPS 的方案，作者确认后，AI 实现程序、代理、自动测试与第 19 章初稿。
- **第五轮审查**（使用 Claude Code）：提交前作者要求整体收尾审查，由另一个 AI 代理独立阅读代码并复现缺陷，再逐项核实；作者决定全部修正，AI 实现修正与测试（第 2.1 节），并整理了 [history.md](history.md)。

### 4.3 如何保证结果可信

- 所有代码都在 QEMU 中实际运行验证，文档中的输出和数据都来自真实运行。
- 修复缺陷时先写能复现问题的测试，在修复前的内核上确认失败，再修复。例如：
  - 并发 `close`（第 12 章）；
  - 已删除目录与长文件名（第 2.1 节）；
  - TLB 刷新的对照实验（第 12 章）。
- AI 生成的推测性结论在文档中标明"推测"或"没有验证"，例如第 12 章并发 `close` 对照实验中测试卡住的具体原因。
- 发现的问题如实记录：
  - CI 中出现过一次失败。它的日志需要仓库管理员权限才能下载，文档说明了没有确认原因；
  - 依赖调度时机的测试，记录了修改前后的数据（第 3 章 3.11 节、第 10 章 10.6 节）。

### 4.4 成果

- 本仓库 `base-lab9` 之后的大部分代码、测试与文档初稿由 AI 在作者指导下完成，见 `git log base-lab9..main`。
- 作者负责确定方向、审查与取舍，并测试使用效果。例如：
  - `ls` 列对齐的问题，是作者在使用中发现、提出后修复的；
  - CI 的一次失败，是作者在 GitHub 上发现后提出的。
- 交互记录由作者另行导出保存。
