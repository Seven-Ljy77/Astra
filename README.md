# Astra

Astra 是一个面向 RISC-V（RV64GC，Sv39）的小型教学操作系统内核，使用 C、RISC-V 汇编与 Rust 编写，设计参考 MIT xv6，
起源于华东师范大学操作系统课程（ECNU-OSLAB-2026）的 9 次实验。`main` 分支用于参加
「2026 全国大学生计算机系统能力大赛·操作系统设计赛（华东区域赛）·OS 原理赛道·内核实现方向」。

- 平台：QEMU `virt` 机器，2 核，OpenSBI 引导（`-bios default`）；VisionFive2 相关驱动（`src/kernel/fs/sdio.c`）原样保留，未验证。
- 基础版本：git tag `base-lab9`（完成 lab1~lab9 的教学内核）；其后的提交是增量贡献，详见 [docs/design.md](docs/design.md)。

## 构建与运行

依赖：`riscv64-linux-gnu-gcc` 工具链、`qemu-system-riscv64`、`xxd`、宿主机 `gcc`（用于生成磁盘映像的 mkfs）、
Rust 工具链（rustup 安装，需要 `riscv64gc-unknown-none-elf` 目标：`rustup target add riscv64gc-unknown-none-elf`）。
没有 Rust 工具链时可以用 `make run RUST=0` 构建纯 C 的内核。

```bash
make run                  # 默认进入 /bin/sh, 可用 ls cat cp mv vim gcc 等命令
make run PROG=test_2      # 启动测试程序 /test/test_2 (test_1 ~ test_24)
make run SCHED=rr         # 使用基础版本的轮转调度器 (默认是 MLFQ)
make run RUST=0           # 不编译 Rust 模块 (src/kernel/rust)
make run TEST=3           # lab7/lab8 的内核/用户测试 (TEST=1~7)
make run FSLOG=0          # 文件系统不使用日志, 每次修改直接写盘 (与基础版本相同)
make run NET=0            # 没有网卡 (默认有一块virtio网卡, 在shell里可以 ping 10.0.2.2)
make run-keep             # 用上一次的磁盘映像启动 (make run 每次都会重新生成磁盘)
make fsck                 # 在宿主机上检查磁盘映像的一致性
make test                 # 回归: 依次运行全部 test_N (另有 make labtest、make crashtest、make jobtest、make panictest、make nettest、make codetest, 见 docs/testing.md)
make demo                 # 自动演示主要功能, 约一分半钟 (见 docs/demo.md)
make clean                # 切换 TEST / PROG 之前必须先 clean
```

全部命令、参数与默认值见 [docs/make.md](docs/make.md)。

Astra 里自带 C 编译器 `/usr/bin/gcc`（拓展八），可以在 shell 中直接编写、编译、运行 C 程序：

```
/home $ vim hello.c                  # 或者直接编译自带的示例: gcc demo/hello.c -o hello
/home $ gcc hello.c -o hello
/home $ ./hello
```

头文件在 `/usr/include`，C 库源码在 `/usr/lib/libc.c`，数学库在 `/usr/lib/libm.c`（编译时加 `-lm`），shell 启动后位于用户的工作区 `/home`，`/home/demo` 下有排序、文件、管道、信号、计算器、生命游戏、行星轨道（`gcc demo/orbit.c -o orbit -lm`）等示例。
也可以用浏览器编辑：`make run` 启动，在 Astra 里运行 `code &`（默认打开 `/home`，也可用 `code / &` 打开根目录），打开 `http://localhost:8001/`（拓展十七）；页面下方是一个真正的终端，可以运行 `sh`、`vim`、`python`（拓展十八）。
`make gcc-host` 生成宿主机版本的编译器（`target/qemu/host/gcc --sysroot=src/user/sysroot ...`），`make gcc-asmcheck` 把汇编器与 GNU as 逐字节对比，`make libm-check` 把浮点输入输出和数学函数与 glibc 对比。

`test_4` 与 `test_1` 需要键盘输入（行缓冲，回车提交），按照屏幕提示输入即可。`TEST=4~7` 为 lab8 的内核态自测，
不会自动关机，用 Ctrl-A X 退出 QEMU。

## 目录结构

```
src/kernel/{arch,boot,lock,lib,mem,trap,proc,syscall,fs,net}   内核 (C 与汇编)
src/kernel/rust                                            内核的 Rust 部分 (no_std 静态库, 与 C 链接进同一个内核)
src/user/initcode.c                                        用户态的第一个程序, 启动 shell 或 PROG 指定的程序
src/user/{bin,sbin,usr.bin,test}                           用户程序, 分别装到磁盘的 /bin /sbin /usr/bin /test
src/user/lib                                               用户程序的公共代码: 系统调用封装、线程库、域名查询、HTTP
src/user/{gcc,python}                                      C 编译器与 Python 解释器 (装到 /usr/bin)
src/user/sysroot                                           直接复制到磁盘的文件, 目录结构与磁盘相同: /usr/include /usr/lib /usr/share /home /test
src/mkfs                                                   磁盘映像生成工具与一致性检查工具 fsck (运行在宿主机上)
mk/                                                        Makefile 的各部分: 构建选项、用户程序与磁盘、QEMU、测试
scripts/                                                   自动化测试脚本 (回归、lab 测试比对、断电实验、按键) 与演示脚本
kernel.ld / user.ld / user_test.ld                          链接脚本
docs/                                                      设计文档
```

## 文档

- [docs/README.md](docs/README.md)：文档索引与阅读顺序
- [docs/demo.md](docs/demo.md)：功能演示——按场景展示主要功能，可以用 `make demo` 自己运行一遍
- [docs/highlights.md](docs/highlights.md)：设计总览——整体思路、重点与创新点、功能测试与性能数据汇总
- [docs/teaching.md](docs/teaching.md)：教学使用指南——按主题的阅读路线、课堂对照实验、练习题
- [docs/architecture.md](docs/architecture.md)：架构总览（模块分层、启动流程、地址空间、系统调用路径、文件系统格式、测试一览）
- [docs/labs.md](docs/labs.md)：lab1~lab9 各阶段的功能、实现要点与验证结果
- [docs/extensions/](docs/README.md#拓展改造)：拓展一（写时复制 + 懒分配）、拓展二（管道 + shell）、拓展三（MLFQ 调度器）、拓展四（系统信息与进程管理）、拓展五（Rust 模块接入）、拓展六（Rust ELF 解析）、拓展七（信号机制与 Ctrl-C）、拓展八（C 编译器 gcc）、拓展九（文件系统日志）、拓展十（内存紧张时不 panic 与缓冲区借页）、拓展十一（作业控制）、拓展十二（线程）、拓展十三（文件系统语义补全）、拓展十五（网络）、拓展十六（Python 解释器）、拓展十七（浏览器编辑器）与拓展十八（伪终端与网页终端）的设计、测试与数据，每章一个文件
- [docs/design.md](docs/design.md)：基础版本、增量贡献与回归测试、引用来源与授权、AI 工具使用说明

## 许可

- 源码使用 [GNU GPL v2](LICENSE)。Astra 在 ECNU-OSLAB-2026 课程框架的基础上开发，课程框架以 GPL v2 发布，因此本项目沿用同一许可证。本项目新增部分的版权归 Seven-Ljy77（2026），同样以 GPL v2 发布。
- 文档（`docs/` 与本 README）使用 CC-BY-SA 4.0。
- 源码文件开头注明了来源（课程框架 / 本项目原创）以及参考资料；`src/user/sysroot` 下的 C 库、头文件、示例与测试用例都是本项目原创，不逐个标注。汇总见 [docs/design.md 第 3 节](docs/design.md#3-引用来源与授权)。
