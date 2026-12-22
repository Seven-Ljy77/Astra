> [← 上一章](13-fs-semantics.md) · [文档索引](../README.md) · [下一章 →](15-network.md)

# 14 引用说明

- 管道的环形缓冲区与睡眠/唤醒的整体思路与 MIT xv6 的 pipe 相似；本实现自行编写，在字节计数、与 `file_t` 的集成和关闭语义上有所不同。
- COW 使用 PTE 保留位做标记是通用做法。
- MLFQ 的规则（多级队列、用完时间片降级、睡眠保持级别、周期性提升）来自经典教材 Remzi H. Arpaci-Dusseau 等《Operating Systems: Three Easy Pieces》第 8 章的思想；代码为本项目自行编写，唤醒放队头、IPI 抢占、`wfi` 空闲等是本项目的设计。
- 终端控制使用标准 ANSI/VT100 转义序列。
- 信号机制（发送/投递分离、在用户栈上保存现场、`sigreturn`、进程组与终端前台进程组、`128 + 信号号` 的退出码惯例）沿用 Unix/POSIX 的设计，参考了 xv6 的 kill 实现思路与 Linux 的公开文档（`signal(7)`、`setpgid(2)`、`tcsetpgrp(3)`）；代码为本项目自行编写。
- ELF 文件格式与各字段含义依据 System V ABI 的 ELF 规范与 RISC-V ELF psABI（`EM_RISCV = 243`）；校验逻辑为本项目自行设计编写。
- Rust 与 C 混合链接的方式（`no_std` 静态库、`extern "C"`、`#[panic_handler]`）是 Rust 嵌入式/裸机开发的通用做法，参考 Rust 官方文档《The Embedonomicon》与 `core` 库文档；代码为本项目自行编写。
- C 编译器（[第 8 章](08-gcc.md)）的整体结构（预处理 token 与 hideset 宏展开、递归下降分析、栈式代码生成、用 `Initializer` 树处理初始化器）参考了 Rui Ueyama 的 chibicc（MIT License）的设计思路，宏展开算法出自 Dave Prosser 的 C 预处理器算法；指令编码依据《The RISC-V Instruction Set Manual》，调用约定、寄存器名与 `li` 的分解方式依据 RISC-V ELF psABI 与 GNU as 的行为（用 `make gcc-asmcheck` 逐字节对照）；`malloc` 的空闲链表算法来自 Kernighan 与 Ritchie《The C Programming Language》第 8.7 节，`rand` 使用 C 标准中给出的示例实现，数学库使用的双倍精度（double-double）算术和泰勒级数是公开的算法，结果以 glibc 为准检验，没有复制它的代码，词频统计示例中的 FNV-1a 是公开的哈希算法。编译器、汇编器、C 库与测试代码均为本项目自行编写，没有复制上述来源的代码。
- 文件系统日志（第 9 章）的基本做法——`begin_op/end_op` 界定操作、`log_write` 登记并钉住缓存块、"写日志数据 → 写日志头（提交点） → 写回原位置 → 清空日志头"、启动时重放——沿用 MIT xv6 `kernel/log.c` 的设计思路（MIT License），代码为本项目自行编写；提交记录的校验和借鉴了 Linux ext4/jbd2 "commit block 带校验和"的思想，校验算法是公开的 FNV-1a；定期 `sync` 的 `update` 进程沿用早期 Unix `/etc/update` 的做法。位图块单独预留、延迟提交的条件、可重入的操作、断电注入与 `fsck` 工具为本项目的设计。
- 作业控制（[第 11 章](11-job-control.md)）的语义——停止信号与 `SIGCONT`、`waitpid` 的 `WUNTRACED` 与 `0x7f` 形式的停止状态、后台进程读终端收到 `SIGTTIN`、孤儿进程组收到 `SIGHUP` + `SIGCONT`、shell 的 `jobs/fg/bg` 与"There are stopped jobs"提醒——依据 POSIX 与 Linux 的公开文档（`signal(7)`、`waitpid(2)`、`credentials(7)`）以及 bash 的行为；被停止打断的系统调用重新执行（把 pc 退回到 `ecall`）借鉴了 Linux `ERESTARTSYS` 的思路。代码为本项目自行编写。
- 线程（[第 12 章](12-threads.md)）：线程组、`exit` 结束整个进程、发给进程的信号由一个线程处理、停止与继续作用于整个进程等语义依据 POSIX 线程与 Linux 的公开文档（`clone(2)`、`pthreads(7)`、`signal(7)`）；把共享资源拆成带引用计数的 `mm`、文件表沿用 Linux `mm_struct` / `files_struct` 的思路；futex 的接口语义依据 Linux `futex(2)`，用户态互斥锁的算法来自 Ulrich Drepper《Futexes Are Tricky》中的 mutex2；远程 TLB 刷新使用 RISC-V SBI 规范的 RFENCE 扩展（`sbi_remote_sfence_vma`，由 OpenSBI 实现）。代码为本项目自行编写。
- 文件系统语义（[第 13 章](13-fs-semantics.md)）：`rename` 的行为（替换已有目标、同一文件时什么都不做）与 `O_TRUNC`、`O_APPEND` 的语义依据 POSIX 与 Linux 的公开文档（`rename(2)`、`open(2)`）；用一把锁串行化跨目录改名的做法沿用 Linux `s_vfs_rename_mutex` 的思路；目录项按块扫描的做法与 MIT xv6 的目录相似。代码为本项目自行编写。
- 网络（[第 15 章](15-network.md)）的报文格式与行为依据公开的 RFC（826、791、792、768、1035、1071、1122、1123、1350、1945、5961、6298、6582、9293），网卡接口依据 virtio 1.1 规范；ICMP 套接字由内核填写标识符的做法与 Linux 的非特权 ping 套接字相同。代码为本项目自行编写。
- Python 解释器（[第 16 章](16-python.md)）：语言与标准库的行为依据《Python 语言参考》《Python 标准库》3.10 版，并以 CPython 3.10 的实际输出为准；字典的“紧凑数组 + 下标表”布局、数值的哈希规则、`random` 的种子与取值方式与 CPython 公开的行为相同；保守式标记-清除出自 Boehm 与 Weiser（1988），MT19937 出自 Matsumoto 与 Nishimura（1998），C3 方法解析顺序、Knuth《The Art of Computer Programming》的长除法算法 D、双倍精度（double-double）算术都是公开的算法。代码、标准库模块与测试程序均为本项目自行编写，没有复制 CPython 的代码；`/test/pytest` 下的预期输出由 CPython 运行本项目的测试程序生成。
- 浏览器编辑器（[第 17 章](17-code.md)）：用透明的输入框叠加着色文字是网页编辑器的常见做法；`ETag` 与 `If-Match` 的用法依据 RFC 9110。页面的配色与布局参考了 VS Code 的 Dark Modern 风格；页面、图标与服务端均为本项目自行编写，没有使用 VS Code 或其他编辑器组件的代码。
- 伪终端与网页终端（[第 18 章](18-pty-terminal.md)）：伪终端、控制终端与挂断的语义依据 POSIX 与 Linux 的 pty(7)、termios(3)；WebSocket 协议依据 RFC 6455，握手用的 SHA-1 依据 RFC 3174；转义序列依据 ECMA-48 与 xterm 的控制序列说明。内核代码、服务端与终端模拟器均为本项目自行编写，没有使用 xterm.js 或其他终端组件的代码。
- 编程助手（[第 19 章](19-astracode.md)）：接口依据 DeepSeek 与 OpenAI 公开的 Chat Completions 文档，JSON 语法依据 RFC 8259；界面的风格参考了 Claude Code 的命令行界面。对话循环、工具、JSON 处理与代理均为本项目自行编写，没有使用 Claude Code 或其他助手的代码。
- 其余内容为本项目原创。

---

> [← 上一章](13-fs-semantics.md) · [文档索引](../README.md) · [下一章 →](15-network.md)
