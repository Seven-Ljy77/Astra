> [文档索引](README.md)

# 设计总览：思路、重点与创新点、测试汇总

本文是设计文档的总览：先说明整体思路，再列出重点与创新点，最后汇总功能测试与性能（对照实验）数据。每一项的细节都在对应的章节里，这里只给结论和链接。

## 1 设计思路

Astra 从课程实验的基础版本（tag `base-lab9`，见 [labs.md](labs.md)）出发，做了 18 项拓展（[第 14 章](extensions/14-references.md)是引用说明，不计在内）。选题和做法遵循三条原则：

1. **从基础版本的具体问题出发**。每一章都先写"基础版本怎么做、问题在哪里"，再写"现在怎么做"。例如：
   - fork 要复制全部数据页（拓展一）；
   - 页表页耗尽时内核 panic，普通用户程序就能触发（拓展十）；
   - 断电后文件系统可能不一致（拓展九）；
   - 交互进程要排在计算进程后面等 CPU（拓展三）。
2. **每个改进都能做对照实验**。重要的改动都保留了回到旧做法的编译开关，用同一个测试在两种构建下比较：

   | 开关 | 回到 |
   | --- | --- |
   | `EAGER_FORK=1` | fork 立即复制 |
   | `SCHED=rr` | 轮转调度 |
   | `RUST=0` | 不编译任何 Rust 代码：ELF 解析改用 C 版，没有网络 |
   | `FSLOG=0` | 不写日志、直接写盘 |
   | `NO_SHOOTDOWN=1` | 不刷新其他核的 TLB |
   | `NO_BORROW=1` | 磁盘缓冲区不向用户区借页 |

   文档里的数据都是实际运行得到的。
3. **测试与代码一起写**。每个拓展都有自己的测试程序（`test_5` ~ `test_24`），并纳入一条命令的回归测试（`make test`），在 GitHub Actions 上随每次推送运行。修复缺陷时先写能复现问题的测试，在修复前的内核上确认失败，再修复。

模块组织沿用课程框架的目录结构（`src/kernel/{arch,boot,lock,lib,mem,trap,proc,syscall,fs}`），新增的功能放进对应模块，只为网络和 Rust 部分增加了 `net` 与 `rust` 两个目录，模块之间的依赖方向保持不变（见 [architecture.md](architecture.md)）。

## 2 重点与创新点

| 方面 | 内容 | 章节 |
| --- | --- | --- |
| 内存 | 写时复制与懒分配：fork 不复制数据页，堆、mmap、栈按需分配，统一的缺页处理；物理页引用计数，释放从 O(空闲页数) 降为 O(1) | [第 1 章](extensions/01-cow-lazy.md) |
| 内存 | 内存耗尽时不 panic：页表页分配失败时错误逐层传回 fork/exec/brk/缺页；内核页或用户页不足时磁盘缓冲区交还页面（回收函数由 fs 注册给 mem，模块依赖方向不变）；缓冲区在内核页不够时借用空闲的用户页，8MB 文件读两遍从读盘 4103 次降到 0 次 | [第 10 章](extensions/10-oom.md) |
| 调度 | MLFQ：4 级队列、唤醒放队头、IPI 抢占其他核上的低优先级进程、空闲核 `wfi`；时间片按实际运行时间扣除（而不是按时钟滴答抽样），同一级内累计，不能靠睡眠逃避降级 | [第 3 章](extensions/03-mlfq.md) |
| 文件系统 | 日志：提交记录带校验和（4KB 的块写入不是原子的）、位图块在日志中单独预留（删除大文件不会撑爆日志）、延迟提交与 `update` 进程；断电注入（`CRASH=1`）+ 宿主机 `fsck` + 对每一个可能的断电点自动做实验 | [第 9 章](extensions/09-fs-log.md) |
| 文件系统 | 语义补全：多块目录、`O_TRUNC`/`O_APPEND`、原子的 `rename`（改名期间读者总能看到旧文件或新文件，断电后只有改名前后两种状态） | [第 13 章](extensions/13-fs-semantics.md) |
| 进程 | 信号与进程组、Ctrl-C 只中断前台任务；作业控制：停止/继续、被停止打断的系统调用继续后重新执行（把 pc 退回到 `ecall`）、Ctrl-Z/`fg`/`bg` | [第 7 章](extensions/07-signal.md)、[第 11 章](extensions/11-job-control.md) |
| 进程 | 线程：把进程拆成引用计数的 `mm_t`/`files_t` 与执行流；trapframe 按槽位映射，trampoline 一行未改；拷贝用户数据时钉住页面；撤销映射后通过 SBI 刷新其他核的 TLB；futex 与用户态互斥锁、条件变量；信号、停止、fork、exec 的多线程语义 | [第 12 章](extensions/12-threads.md) |
| 语言 | Rust 与 C 链接进同一个内核：`no_std` 静态库、双向 FFI、输出与 panic 桥接；exec 的 ELF 解析用 Rust 重写，边界与溢出全部检查 | [第 5 章](extensions/05-rust-build.md)、[第 6 章](extensions/06-rust-elf.md) |
| 网络 | virtio 网卡驱动与用 Rust 编写的协议栈（ARP、IPv4、ICMP、UDP、TCP）：协议部分不接触硬件，同一份代码可以在宿主机上做单元测试，TCP 在会丢失、重复、打乱报文的模拟网线上反复验证；发送不睡眠，收包在中断里直接处理完 | [第 15 章](extensions/15-network.md) |
| 用户态 | 自己编写的 C 编译器 `/usr/bin/gcc`（预处理、语法分析、代码生成、与 GNU as 逐字节一致的汇编器、ELF 输出）和磁盘上的 C 库；支持 `float`、`double`，按 psABI 传参，数学函数误差小于 1 ulp：在 Astra 里用类 vim 编辑器写程序、编译并运行 | [第 8 章](extensions/08-gcc.md) |
| 用户态 | 从零编写的 Python 解释器 `/usr/bin/python`：字节码虚拟机、保守式垃圾回收、任意精度整数、正确舍入的浮点数与数学函数；11 个测试程序的输出与 CPython 3.10 逐字节相同 | [第 16 章](extensions/16-python.md) |
| 用户态 | 浏览器里的代码编辑器 `code`：语法高亮、自动补全、自动缩进，保存到 Astra 的磁盘，在页面下方的终端里编译运行；页面与服务端都是自己编写的。保存使用原子改名，用校验和发现冲突，并拒绝其他网站发来的请求 | [第 17 章](extensions/17-code.md) |
| 终端 | 伪终端：每个终端一份行编辑与前台进程组，进程记录控制终端，挂断时发 `SIGHUP`；浏览器里的终端可以运行 `sh`、`vim`、Python，WebSocket 服务端与终端模拟器都是自己编写的 | [第 18 章](extensions/18-pty-terminal.md) |
| 用户态 | 终端里的 AI 编程助手 `astracode`：AI 用 Astra 自己的 gcc、shell 和文件系统写程序并运行；修改和运行之前征求同意（也可以切换为自动同意），不可信内容中的控制字符不会改写屏幕；支持中文输入 | [第 19 章](extensions/19-astracode.md) |
| 用户态 | 管道、重定向、带行编辑与 Tab 补全的 shell、`ps` `kill` `free` `df` 等工具 | [第 2 章](extensions/02-pipe-shell.md)、[第 4 章](extensions/04-proc-mgmt.md) |
| 工程 | 一条命令的回归测试（含预期失败的判定）、lab 测试的标准输出比对、按键脚本测试、断电实验脚本、可以自动检查输出的功能演示（[demo.md](demo.md)）；GitHub Actions 12 个并行任务；自动化之后的第一轮回归就发现了 virtio 中断处理丢失完成通知的竞争 | [testing.md](testing.md) |

## 3 功能测试汇总

`make test` 依次运行全部测试程序。表中的检查项数是 2026-12-16 一次完整回归（`make test`）中 `[ ok ]` 的行数，全部通过、没有 `[FAIL]`：

| 测试 | 内容 | 检查项 |
| --- | --- | --- |
| `test_1` ~ `test_4` | 教师提供的 lab9 测试 | 输出 `test sucess` |
| `test_5` | 错误路径与内存边界（非法指针、fd 耗尽、目录边界、exec 失败、非法访存只终止自己、已删除目录、长文件名、`mv` 到同一文件） | 47 |
| `test_6` | 写时复制与懒分配 | 17 |
| `test_7` | 管道、`dup2`、`getcwd`、shell 的 `&&`、引号与 `cd` | 23 |
| `test_8` | MLFQ 调度 | 11 |
| `test_9` | 系统信息、`kill`、`waitpid` | 23 |
| `test_10` | 18 个畸形 ELF 文件 | 18（`RUST=0` 下有 6 个预期失败） |
| `test_11` | 信号与进程组、浮点现场、信号与睡眠的竞争 | 27 |
| `test_12` | gcc 的汇编器 | 13 |
| `test_13` | gcc 的语言特性与错误用例 | 37（其中 14 个程序内部共 694 项检查） |
| `test_14` | 11 个示例程序与宿主机 GCC 编译结果的输出对比 | 22 |
| `test_15` | 文件系统日志 | 18 |
| `test_16` | 内存耗尽 | 13 |
| `test_17` | 作业控制 | 16 |
| `test_18` | 线程 | 24 |
| `test_19` | 超过一个块的目录 | 19 |
| `test_20` | 打开时清空与追加写 | 14 |
| `test_21` | 原子改名 | 17 |
| `test_22` | 网络：套接字、ICMP、UDP、TCP、域名查询、文件下载 | 41 |
| `test_23` | Python 解释器 | 24 |
| `test_24` | 伪终端 | 33 |

另外还有几项测试：

- `make labtest`：lab7/lab8 的内核自测 `TEST=1~7`，与保存的标准输出逐行比对。
- `make crashtest`：断电实验，日志版本 20 个抽样断电点全部一致。
- `make jobtest`：作业控制与 Tab 补全的按键测试，14 项。
- `make panictest`：四种内核 panic，16 项。
- `make nettest`：宿主机与 Astra 用 HTTP 互传文件，18 项。
- `make codetest`：浏览器编辑器的服务端与网页终端，69 项。
- `make agenttest`：编程助手，使用假的模型服务，56 项。
- `make gcc-asmcheck`：汇编器与 GNU as 逐字节对比。
- `make libm-check`：C 库的浮点输入输出与 glibc 逐字节对比，数学函数误差小于 1 ulp。
- `make demo`：按场景演示主要功能并检查输出，40 项。
- `cargo test`：Rust ELF 解析与网络协议栈的单元测试，33 项。

`make test` 在三种构建下都要通过：默认、`RUST=0`、`FSLOG=0`。

## 4 性能与对照实验汇总

QEMU 的时钟是模拟时钟，耗时类数据只用于同一环境下的相对比较。

| 对照 | 指标 | 旧做法 | 新做法 | 章节 |
| --- | --- | --- | --- | --- |
| fork：立即复制 vs 写时复制 | fork 耗时 / 消耗的用户页 | 5052 us、4236 us / 2056 页 | 968 us、901 us / 1 页 | [第 1 章](extensions/01-cow-lazy.md) |
| 调度：轮转 vs MLFQ（4 个计算进程 + 1 个交互进程，2 核） | 交互进程 `sleep(1)` 的平均 / 最长耗时 | 160~205 ms / 300 ms | 100 ms / 100 ms | [第 3 章](extensions/03-mlfq.md) |
| 调度：唤醒刷新时间片 vs 累计用时（2 个一直计算、2 个用完之前就睡眠，2 核约 10 秒） | 一直计算的 / 提前睡眠的各得的 CPU 滴答 | 23 / 77 | 71~76 / 23~30 | [第 3 章](extensions/03-mlfq.md) |
| 文件系统：直接写盘 vs 日志 | 写 1MB 文件的写盘次数 / 耗时 | 1276 次 / 156 ms | 550 次 / 85 ms | [第 9 章](extensions/09-fs-log.md) |
| | 创建 100 个小文件 | 812 次 / 116 ms | 232 次 / 64 ms | |
| | 删除它们 | 767 次 / 98 ms | 18 次 / 20 ms | |
| | 断电后 `fsck` 报告不一致的断电点 | 127 个中 112 个 | 100 个中 0 个 | |
| 睡眠锁：释放时总是扫描进程表 vs 有等待者才扫描 | 8MB 文件读两遍 / 删除 100 个小文件 | 162~169 ms / 21~22 ms | 74~78 ms / 9 ms | [design.md 2.1 节](design.md) |
| ELF 解析：C vs Rust | `test_10` 18 个畸形 ELF 用例中失败的 | 6 个 | 0 个 | [第 6 章](extensions/06-rust-elf.md) |
| 线程：1 个 vs 2 个（2 核） | 同样的计算（40 亿次乘加）耗时 | 28~30 滴答 | 14~15 滴答 | [第 12 章](extensions/12-threads.md) |
| 线程：不刷新 vs 刷新其他核的 TLB | `munmap` 后另一个线程的写入 | 3 次中 1 次写进已释放的页面、1 次破坏内核空闲链表导致 panic | 5 次都立即缺页 | [第 12 章](extensions/12-threads.md) |
| 线程：不加锁 vs 互斥锁 | 4 个线程各做计数加 1 | 400 万次中保留 110 万~230 万次 | 8 万次全部保留 | [第 12 章](extensions/12-threads.md) |

## 5 代码规模

以下按 `git ls-files` 统计源码行数（含注释与空行，统计于 2026-12-22）：

| 部分 | 行数 |
| --- | --- |
| 内核 C 与汇编（`src/kernel`，不含 Rust） | 14790 |
| 内核 Rust（`src/kernel/rust/src`） | 3696 |
| C 编译器（`src/user/gcc`） | 9549 |
| 编译器使用的 C 库、头文件与示例（`src/user/sysroot`） | 6807 |
| Python 解释器（`src/user/python`） | 12832 |
| Python 标准库、测试与示例（`src/user/sysroot` 下的 `.py`） | 2121 |
| 其他用户程序与测试（`src/user`） | 13603 |
| 宿主机工具 `mkfs`、`fsck`（`src/mkfs`） | 988 |
| 浏览器编辑器与欢迎页的网页（`src/user/sysroot` 下的 `.html`、`.js`） | 1943 |
| 测试与演示脚本（`scripts`） | 2093 |
| 编程助手的宿主机代理（`tools`） | 80 |

基础版本 `base-lab9` 的 `.c/.h/.S/.rs` 共 9881 行，现在共 61906 行；截至 2026-12-22（提交 `89e9004`），`base-lab9` 之后有 203 个提交（含 3 个 lab0 文档提交与 3 个合并提交）。各文件与课程框架的对应关系见 [design.md 第 3 节](design.md#3-引用来源与授权)。

---

> [文档索引](README.md)
