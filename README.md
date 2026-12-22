# Astra

Astra 是一个面向 RISC-V（RV64GC，Sv39）的教学操作系统内核，使用 C、RISC-V 汇编与 Rust 编写，在 QEMU `virt` 机器上以 2 核运行。

它起源于华东师范大学操作系统课程（ECNU-OSLAB-2026）的 9 次实验，设计参考 MIT xv6。完成实验后的内核是基础版本（git tag `base-lab9`），在此之上又做了 17 项拓展：内存、调度、文件系统、进程与线程、网络，以及能在系统里直接编写和运行程序的用户环境。

本项目参加「2026 全国大学生计算机系统能力大赛·操作系统设计赛（华东区域赛）」OS 原理赛道，内核实现方向。

## 架构

![Astra 架构图：用户态程序与用户库、内核各模块、硬件平台](docs/images/architecture.svg)

模块分层、启动流程、地址空间与系统调用路径的详细说明见 [docs/architecture.md](docs/architecture.md)。

## 主要功能

| 方面 | 内容 | 详细文档 |
| --- | --- | --- |
| 内存 | 写时复制、懒分配；内存耗尽时返回错误而不是 panic | [第 1 章](docs/extensions/01-cow-lazy.md)、[第 10 章](docs/extensions/10-oom.md) |
| 进程与调度 | MLFQ 调度、信号、作业控制、线程与 futex、伪终端 | [第 3 章](docs/extensions/03-mlfq.md)、[第 7 章](docs/extensions/07-signal.md)、[第 11 章](docs/extensions/11-job-control.md)、[第 12 章](docs/extensions/12-threads.md)、[第 18 章](docs/extensions/18-pty-terminal.md) |
| 文件系统 | 日志与断电恢复、多块目录、原子改名 | [第 9 章](docs/extensions/09-fs-log.md)、[第 13 章](docs/extensions/13-fs-semantics.md) |
| 网络 | virtio 网卡驱动，用 Rust 编写的 TCP/IP 协议栈，套接字 | [第 15 章](docs/extensions/15-network.md) |
| Rust | 与 C 链接进同一个内核，用于 ELF 解析和网络协议栈 | [第 5 章](docs/extensions/05-rust-build.md)、[第 6 章](docs/extensions/06-rust-elf.md) |
| 用户环境 | shell 与常用工具、进程管理命令、C 编译器、Python 解释器、浏览器里的代码编辑器与终端 | [第 2 章](docs/extensions/02-pipe-shell.md)、[第 4 章](docs/extensions/04-proc-mgmt.md)、[第 8 章](docs/extensions/08-gcc.md)、[第 16 章](docs/extensions/16-python.md)、[第 17 章](docs/extensions/17-code.md) |

实际运行的效果与截图见 [功能演示](docs/demo.md)。

## 快速开始

依赖：`riscv64-linux-gnu-gcc` 工具链、`qemu-system-riscv64`、`xxd`、宿主机 `gcc`，以及通过 rustup 安装的 Rust（`rustup target add riscv64gc-unknown-none-elf`）。运行演示和部分测试还需要 `python3`。

```bash
make run      # 编译并启动, 进入 shell; 先按 Ctrl-A 再按 x 退出
make demo     # 自动演示主要功能, 约一分半钟
make test     # 回归测试
make clean    # 切换编译选项之前先执行
```

没有 Rust 时，给命令加上 `RUST=0` 可以构建纯 C 的内核（没有网络）。全部命令与参数见 [docs/make.md](docs/make.md)。

## 文档

| 文档 | 内容 |
| --- | --- |
| [文档索引](docs/README.md) | 阅读顺序，以及全部拓展章节的列表 |
| [设计总览](docs/highlights.md) | 整体思路、重点与创新点、测试与性能数据 |
| [功能演示](docs/demo.md) | 按场景展示主要功能，附截图 |
| [架构总览](docs/architecture.md) | 模块分层、启动流程、地址空间、文件系统格式 |
| [课程实验](docs/labs.md) | 基础版本 lab1 ~ lab9 的功能与验证结果 |
| [测试说明](docs/testing.md) | 自动化测试与持续集成 |
| [教学使用指南](docs/teaching.md) | 阅读路线、课堂对照实验、练习题 |
| [披露说明](docs/design.md) | 基础版本与增量贡献、引用来源、AI 工具使用说明 |

## 目录结构

```
src/kernel/     内核: C 与汇编按模块分目录, rust/ 是 Rust 部分
src/user/       用户程序、用户库、C 编译器、Python 解释器; sysroot/ 原样复制到磁盘
src/mkfs/       在宿主机上生成和检查磁盘映像的工具
mk/  scripts/   Makefile 的各部分; 测试与演示脚本
docs/           设计文档
```

## 许可

- 源码使用 [GNU GPL v2](LICENSE)，与所基于的 ECNU-OSLAB-2026 课程框架相同。本项目新增部分的版权归 Seven-Ljy77（2026）。
- 文档（`docs/` 与本 README）使用 CC-BY-SA 4.0。
- 源码文件开头注明了来源（课程框架 / 本项目原创）以及参考资料；`src/user/sysroot` 下的 C 库、头文件、示例与测试用例都是本项目原创，不逐个标注。汇总见 [docs/design.md 第 3 节](docs/design.md#3-引用来源与授权)。
