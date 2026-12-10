# 设计说明

> 本文随开发推进持续补充。当前阶段：基础版本（lab1~lab9）已完成并经过一轮代码审查，拓展改造尚未开始。

## 1 基础版本与增量贡献

- **基础版本**：git tag `base-lab9`。它是依据华东师范大学操作系统课程 9 次实验要求实现的小型内核，
  含：机器启动、物理/虚拟内存、中断与时钟、多进程与调度、系统调用、virtio 磁盘、块缓冲、inode/目录、文件与设备、exec、控制台。
  各阶段功能见 [labs.md](labs.md)。
- **增量贡献**：`base-lab9` 之后的提交。目前（代码审查与优化阶段）包括：
  - 健壮性：用户程序传入的任何参数都不能让内核 panic。物理内存耗尽时 `mmap / brk / fork / exec` 返回错误并回滚已做的映射；
    `mmap_region` 节点仓库耗尽返回错误；未知系统调用号返回 -1；堆不能收缩到程序映像以下；
    自旋锁重复获取或误释放直接 panic 以便定位。
  - 性能：buffer 缓存增加按块号的哈希表（LRU 链表只负责淘汰）；`memset / memmove` 对齐时按 8 字节批量处理；`N_INODE` 扩大到 256。
  - 测试：`test_5` 覆盖错误路径与内存边界（共 37 项检查）。
  - 清理遗留的调试输出与过时注释。

  - 拓展一：写时复制 fork 与懒分配；拓展二：管道、重定向与用户态 shell（含行编辑）；拓展三：多级反馈队列调度器；拓展四：系统信息与进程管理命令（uname、free、df、ps、kill、uptime、sleep）及 shell 后台任务（&、jobs）；拓展五：Rust 模块接入（Rust `no_std` 静态库与 C 链接进同一个内核，双向调用、输出与 panic 桥接，`RUST=0` 可退回纯 C）；拓展六：exec 的 ELF 校验与解析用 Rust 重写（边界检查、溢出检查、不截断，Rust 版正确拒绝基础版本处理不当的 7 类畸形文件；C 侧同时修复「截断的可执行文件让内核 panic」与偏移被截断成 32 位的问题，两种构建下用户提供的 ELF 都不会再让内核停机；`test_10` 18 个畸形 ELF 用例）；拓展七：信号机制与 Ctrl-C（信号的发送与投递、用户处理函数与 sigreturn、进程组与控制台前台进程组，Ctrl-C 只中断前台任务，`test_11`）；拓展八：自行编写的 C 编译器 `/bin/gcc`（预处理器、递归下降语法分析、栈式代码生成、与 GNU as 逐字节一致的两遍汇编器、ELF 输出、按可达性去掉未用到的代码；磁盘上的头文件与约 1600 行的 C 库；`mkfs` 支持一级间接映射；`test_12` ~ `test_14`，其中 `test_14` 把 9 个示例程序与宿主机 GCC 编译的版本逐字节对比输出），用户可以在 Astra 里用 vim 编写、用 gcc 编译并运行 C 程序。设计与测试见 [extensions.md](extensions.md)。

  后续的 Rust 模块在此补充。

## 2 引用来源与授权

| 来源 | 用途 | 授权 |
| --- | --- | --- |
| ECNU-OSLAB-2026 课程框架（教师提供的实验仓库） | 目录结构、数据结构定义、`virtio.c`、`sdio.c`（VisionFive2 SD 卡驱动，参考 Ailen 的实现）、`mkfs`、`console.c`、`device.c` 中的读写函数、`exec.c` 中的 `load_segment / prepare_heap / prepare_stack`、用户态 `help.c / syscall.c / test_1~4.c` 与链接脚本 | 课程资料，按教师要求使用 |
| MIT xv6 | 整体架构思想（trampoline/trapframe、睡眠锁、buffer cache、inode 层次等） | MIT License |
| Rust 工具链与 `core` 库 | 编译 `src/kernel/rust`；内核中链接了 `core` 的格式化等代码 | MIT / Apache-2.0 双许可 |
| chibicc（Rui Ueyama） | C 编译器（拓展八）的设计思路：预处理 token 与 hideset 宏展开、递归下降分析与 AST、栈式代码生成、初始化器的处理方式；代码为本项目自行编写 | MIT License |
| RISC-V 指令集手册、RISC-V ELF psABI、System V ELF 规范 | 汇编器的指令编码、调用约定、ELF 文件格式 | 公开规范 |
| K&R《The C Programming Language》8.7 节 | C 库 `malloc` 的空闲链表算法（重新实现） | 书中算法 |

源码中借鉴或直接来自上述来源的文件在文件头或函数处注明来源。

## 3 AI 工具使用说明

- 工具：Claude Code（Anthropic 的命令行/桌面编码助手）。
- 使用场景：阅读教师实验说明并整合 lab7~lab9 的代码；实现 buffer、bitmap、inode、dentry、文件层、设备文件、exec、系统调用等模块；
  编写测试程序与文档初稿；代码审查与清理。
- 拓展阶段：与作者讨论拓展方向与设计方案；实现 Rust 模块的构建接入（crate 配置、FFI 约定、`kprintln!`、panic 桥接、Makefile 改造），并用 QEMU 启动与完整回归验证；分析基础版本 ELF 加载的缺陷，实现 Rust 的 ELF 校验模块、宿主机单元测试和 `test_10`，在 Rust 与 C 两种构建下实测对比；讨论并实现信号机制、进程组与 Ctrl-C（内核 `signal.c`、控制台、shell 与 kill/ps 的改造、`test_11` 与按键脚本测试）；按作者确定的方向（命令名 gcc、`int` 为 32 位、头文件和 libc 放在磁盘上、不移植现成编译器）设计并实现 C 编译器的全部模块（汇编器、预处理器、语法分析、代码生成、ELF 输出、C 库与头文件）、`mkfs` 的间接映射、`test_12` ~ `test_14` 与示例程序，用 GNU as 交叉验证汇编器、用宿主机原生 GCC 验证测试的预期值、用宿主机 riscv64 GCC 编译参照版本做对比测试。
- 成果：lab7~lab9 的大部分实现、`test_5`、本文档初稿。所有代码均在 QEMU 中实际运行验证，作者负责审查与取舍。
- 交互记录由作者另行导出保存。
