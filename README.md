<p align="center">
  <img src="docs/images/ecnu.webp" alt="华东师范大学校徽" width="140">
</p>

<h1 align="center">Astra</h1>

<p align="center">面向 RISC-V 的教学操作系统内核</p>

| 参赛信息 | |
| --- | --- |
| 赛事 | 2026 全国大学生计算机系统能力大赛·操作系统设计赛（华东区域赛） |
| 赛道与选题方向 | OS 原理赛道，内核实现 |
| 项目名称 | Astra：面向 RISC-V 的教学操作系统内核 |
| 学校 | 华东师范大学 |
| 队伍 | Seven（T2026102699912794） |
| 解说视频 | [百度网盘](https://pan.baidu.com/s/1HQXR2Tc_3l6LPuSt5ynJ_w?pwd=5kig)，提取码 `5kig` |

## 项目简介

Astra 是一个面向 RISC-V（RV64GC，Sv39）的教学操作系统内核，使用 C、RISC-V 汇编与 Rust 编写，在 QEMU `virt` 机器上以 2 核运行。

它起源于华东师范大学操作系统课程（ECNU-OSLAB-2026）的 9 次实验，设计参考 MIT xv6。完成实验后的内核是基础版本（git tag `base-lab9`），在此之上又做了 18 项拓展：内存、调度、文件系统、进程与线程、网络，以及能在系统里直接编写和运行程序的用户环境。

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
| 用户环境 | shell 与常用工具、进程管理命令、C 编译器、Python 解释器、浏览器里的代码编辑器与终端、AI 编程助手 | [第 2 章](docs/extensions/02-pipe-shell.md)、[第 4 章](docs/extensions/04-proc-mgmt.md)、[第 8 章](docs/extensions/08-gcc.md)、[第 16 章](docs/extensions/16-python.md)、[第 17 章](docs/extensions/17-code.md)、[第 19 章](docs/extensions/19-astracode.md) |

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
| [开发历程](docs/history.md) | 从课程实验到参赛版本，各阶段的时间与内容 |
| [披露说明](docs/design.md) | 基础版本与增量贡献、引用来源、AI 工具使用说明 |

## 目录结构

```
Astra/
├── README.md                本文件
├── LICENSE                  源码许可证 (GNU GPL v2)
├── CLAUDE.md                AI 编程工具在本仓库中遵守的协作说明
├── Makefile                 构建入口：编译、链接、生成磁盘映像
├── common.mk                工具链与编译选项
├── mk/                      Makefile 的各部分
│   ├── options.mk           构建选项 (PROG、TEST、RUST、FSLOG 等)
│   ├── user.mk              用户程序与磁盘布局
│   ├── qemu.mk              QEMU 的启动参数
│   └── test.mk              测试与演示命令
├── kernel.ld                内核的链接脚本
├── user.ld、user_test.ld    用户程序的链接脚本
├── registers.xml、.gdbinit.tmpl-riscv    gdb 调试配置
├── .github/workflows/       GitHub Actions 持续集成
├── docs/                    设计文档
│   ├── README.md            文档索引与阅读顺序
│   ├── *.md                 设计总览、架构、课程实验、测试、教学、披露说明等
│   ├── extensions/          拓展改造，每章一个文件
│   └── images/              校徽、架构图与功能演示的截图
├── scripts/                 回归测试、断电实验、按键测试与功能演示脚本
│   └── expected/            lab7、lab8 自测的标准输出
├── tools/                   astracode 在宿主机上的代理 (没有 TLS 时的临时策略)
└── src/
    ├── kernel/              内核
    │   ├── main.c           各模块的初始化
    │   ├── boot/            启动代码
    │   ├── arch/            寄存器访问、SBI 调用
    │   ├── lock/            自旋锁、睡眠锁
    │   ├── lib/             串口、控制台、伪终端、printf、panic
    │   ├── mem/             物理页、页表、写时复制与缺页处理、mmap
    │   ├── trap/            trampoline、中断与异常处理、PLIC、时钟
    │   ├── proc/            进程、线程、调度、信号、exec
    │   ├── syscall/         系统调用的参数检查与分发
    │   ├── fs/              磁盘驱动、块缓冲、日志、inode、目录、文件、管道
    │   ├── net/             网卡驱动、套接字与内核其他部分的连接
    │   └── rust/            全部 Rust 代码：ELF 解析、网络协议栈 (RUST=0 时不编译)
    ├── user/                用户态
    │   ├── initcode.c       第一个用户程序，启动 shell
    │   ├── lib/             用户库：系统调用封装、线程、域名查询、HTTP、JSON、网页终端
    │   ├── bin/             基本命令，装到 /bin：sh、ls、cat、ps 等
    │   ├── sbin/            系统管理程序，装到 /sbin：ifconfig、update
    │   ├── usr.bin/         应用程序，装到 /usr/bin：vim、ping、wget、httpd、code、astracode 等
    │   ├── gcc/             C 编译器，装到 /usr/bin/gcc
    │   ├── python/          Python 解释器，装到 /usr/bin/python
    │   ├── test/            测试程序，装到 /test：test_1 ~ test_24 等
    │   └── sysroot/         原样复制到磁盘的文件，目录结构与磁盘相同
    │       ├── etc/         astracode 的配置模板
    │       ├── home/demo/   C 与 Python 示例程序
    │       ├── usr/include/ C 头文件
    │       ├── usr/lib/     C 库、数学库、Python 标准库
    │       ├── usr/share/   网页编辑器的页面
    │       └── test/        C 编译器与 Python 解释器的测试用例
    └── mkfs/                宿主机工具：生成磁盘映像 (mkfs)、检查一致性 (fsck)
```

## 许可

- 源码使用 [GNU GPL v2](LICENSE)，与所基于的 ECNU-OSLAB-2026 课程框架相同。本项目新增部分的版权归 Seven-Ljy77（2026）。
- 文档（`docs/` 与本 README）使用 CC-BY-SA 4.0。
- 校徽（`docs/images/ecnu.webp`）归华东师范大学所有，仅用于标明参赛学校，不在上述许可范围内。
- 源码文件开头注明了来源（课程框架 / 本项目原创）以及参考资料；`src/user/sysroot` 下的 C 库、头文件、示例与测试用例都是本项目原创，不逐个标注。汇总见 [docs/design.md 第 3 节](docs/design.md#3-引用来源与授权)。
