# make 命令与参数速查

> [返回文档索引](README.md)

这些命令和参数定义在 `Makefile` 与它引入的四个文件里：`mk/options.mk`（编译参数）、`mk/user.mk`（用户程序与磁盘内容）、`mk/qemu.mk`（QEMU 与启动参数）、`mk/test.mk`（测试与演示）。

所有参数都有默认值，什么都不加的 `make run` 就是完整的 Astra。参数写在命令后面，可以同时用几个：

```bash
make clean && make run PROG=test_8 SCHED=rr
```

## 1 先记住一条规则

参数分两类，区别在于**改变之后要不要先 `make clean`**：

| 类别 | 参数 | 改变之后 |
| --- | --- | --- |
| 编译参数 | `PROG` `TEST` `RUST` `FSLOG` `SCHED` `EAGER_FORK` `NO_SHOOTDOWN` `NO_BORROW` `CRASH` `PANIC_TEST` | **必须先 `make clean`** |
| 启动参数 | `NET` `SHARE` `PCAP` | 直接生效 |

编译参数会变成编译器的 `-D` 选项，而 make 只看源文件有没有改过，不知道选项变了。不先 `clean` 也不会报错，只是继续使用旧的程序：例如构建过默认版本后直接运行 `make run PROG=test_2`，启动的仍然是 shell。去掉参数、回到默认值时同样要 `clean`。

测试命令（第 5 节）会自己 `clean`，不受这条规则影响。但它们结束时，`target/` 里留下的是最后一次测试的构建，之后手动 `make run` 前要先 `make clean`。

## 2 参数与默认值

### 运行什么

| 参数 | 默认值 | 可以取的值 | 作用 |
| --- | --- | --- | --- |
| `PROG` | `sh` | 磁盘上的程序名 | 启动后运行的程序。所在的目录由 `mk/options.mk` 根据源码位置决定，例如 `PROG=test_2` 启动 `/test/test_2`；没有这个程序时 `make` 报错 |
| `TEST` | `0` | `0` ~ `7` | `0` 是完整的系统。`1` ~ `7` 是 lab7/lab8 的自测：磁盘里没有 `/bin`，不使用日志，`PROG` 不起作用；`4` ~ `7` 运行完不会自动关机，用 Ctrl-A x 退出。见 [labs.md](labs.md) |

`test_1` 与 `test_4` 需要键盘输入，按屏幕提示输入后回车。

### 功能开关与对照实验

这些开关用来回到基础版本的做法，与默认构建比较。请只写表中列出的值：写错不会报错，例如 `SCHED=abc` 仍然是 MLFQ，而 `RUST`、`FSLOG` 只要不是 `1` 就算关闭。

| 参数 | 默认值 | 改成 | 改后的效果 | 说明 |
| --- | --- | --- | --- | --- |
| `RUST` | `1` | `0` | 不编译任何 Rust 代码：ELF 解析改用 C 版本；网络协议栈没有 C 版本，所以没有网络 | [第 5 章](extensions/05-rust-build.md)、[第 6 章](extensions/06-rust-elf.md) |
| `FSLOG` | `1` | `0` | 文件系统不用日志，每次修改直接写盘 | [第 9 章](extensions/09-fs-log.md) |
| `SCHED` | 不设置（MLFQ） | `rr` | 使用轮转调度 | [第 3 章](extensions/03-mlfq.md) |
| `EAGER_FORK` | 不设置（写时复制） | `1` | `fork` 立即复制全部页面 | [第 1 章](extensions/01-cow-lazy.md) |
| `NO_SHOOTDOWN` | 不设置（刷新） | `1` | 撤销映射后不刷新其他核的 TLB。**这是错误的做法**，只用来说明为什么需要刷新 | [第 12 章](extensions/12-threads.md) |
| `NO_BORROW` | 不设置（借页） | `1` | 磁盘缓冲区不向用户区借空闲页 | [第 10 章](extensions/10-oom.md) |

### 网络（启动参数）

详见[第 15 章](extensions/15-network.md)。只想去掉网卡、保留 Rust 的 ELF 解析时用 `NET=0`，不要用 `RUST=0`。

| 参数 | 默认值 | 可以取的值 | 作用 |
| --- | --- | --- | --- |
| `NET` | `1` | `0` | `0` 表示没有网卡，只能用 `127.0.0.1`；这时下面三个参数不起作用 |
| `HOST_RULES` | TCP 8000–8079 同号转发 | 留空关闭转发 | 默认只监听宿主机的 `127.0.0.1`。在 Astra 运行 `httpd / &` 或 `code &`，分别访问 `http://localhost:8000/` 或 `http://localhost:8001/`。任一端口被占用都会导致 QEMU 启动失败，可用 `make run HOST_RULES=` 启动无转发实例 |
| `SHARE` | `src/user/sysroot/home/demo` | 宿主机上的目录 | Astra 里可以用 `tftp 10.0.2.2 文件名` 下载这个目录中的文件 |
| `PCAP` | 不设置（不记录） | `1` | 把收发的每一帧记录到 `target/net.pcap`，可以用 Wireshark 打开 |

### 测试脚本自动使用的

一般不需要手动写。

| 参数 | 默认值 | 改成 | 作用 | 使用者 |
| --- | --- | --- | --- | --- |
| `CRASH` | 不设置 | `1` | 提供模拟断电的系统调用 | `make crashtest` |
| `PANIC_TEST` | 不设置 | `1` | 提供触发内核 panic 的系统调用 | `make panictest` |

### 平台与工具链

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `PLATFORM` | `qemu` | 另一个值 `vf2`（VisionFive 2 开发板）来自课程框架，本项目没有硬件，没有验证过 |
| `CPUNUM` | `2` | 固定为 2，写其他值会报错 |
| `TOOLPREFIX` | 自动查找 | RISC-V 编译器的前缀，依次查找 `riscv64-linux-gnu-`、`riscv64-unknown-elf-`、`riscv64-elf-`、`riscv64-none-elf-` |
| `CARGO` | 自动查找 | `cargo` 的路径；`PATH` 里没有时用 `~/.cargo/bin/cargo` |

## 3 构建与运行的命令

| 命令 | 作用 | 磁盘 |
| --- | --- | --- |
| `make` | 等于 `make clean` 再 `make run`，最省心，但每次都要完整编译 | 重新生成 |
| `make run` | 编译并启动。退出 QEMU：先按 Ctrl-A，再按 x | 重新生成，上次在 Astra 里创建的文件会丢失 |
| `make run-keep` | 编译并启动 | 使用上一次的，文件都还在 |
| `make debug` | 启动后停住，等待 gdb 连接；另开终端运行 `gdb-multiarch -x .gdbinit` | 重新生成 |
| `make build` | 只编译；加上 `-j$(nproc)` 可以并行 | 不变 |
| `make disk` | 编译并生成磁盘映像，不启动 | 重新生成 |
| `make fsck` | 在宿主机上检查磁盘映像是否一致（先退出 QEMU） | 不变 |
| `make clean` | 删除 `target/`，包括磁盘映像和抓包文件 | 删除 |

`run`、`run-keep`、`debug`、`build`、`disk` 都接受第 2 节的编译参数。`run`、`run-keep`、`debug` 还接受启动参数。

`make demo` 自动启动 Astra 并演示主要功能，见 [demo.md](demo.md)。`SCENE=4` 或 `SCENE="1 3 7"` 只演示指定的场景（默认全部），也可以加 `RUST=0`。它使用单独的 `target/demo*` 目录，不影响上面这些命令的磁盘，也不需要先 `make clean`；但 `make clean` 会一并删除这些目录。

`make proxy` 启动 `astracode` 在宿主机上的代理，监听 127.0.0.1:8100，Ctrl-C 退出，见[第 19 章](extensions/19-astracode.md)。`make run`、`make disk` 等命令加上 `ASTRACODE_CONF=目录/astracode.conf` 可以换用另一份配置（默认 `src/user/sysroot/etc/astracode.conf`）。

## 4 常用组合

| 想做什么 | 命令 |
| --- | --- |
| 日常使用 | `make run` |
| 从宿主机的浏览器访问 Astra | `make run` |
| 保留上次的文件再启动，同时抓包 | `make run-keep PCAP=1` |
| 运行一个测试程序 | `make clean && make run PROG=test_18` |
| 比较两种调度器 | `make clean && make run PROG=test_8`，再 `make clean && make run PROG=test_8 SCHED=rr` |
| 比较两种 fork | `make clean && make run PROG=test_6`，再 `make clean && make run PROG=test_6 EAGER_FORK=1` |
| 没有安装 Rust 的环境 | `make clean && make run RUST=0` |
| lab7 的 bitmap 测试 | `make clean && make run TEST=2` |

更多对照实验见 [teaching.md](teaching.md)。

## 5 测试命令

判断标准和耗时见 [testing.md](testing.md)。这些命令会反复 `make clean`，运行期间不要在同一个目录里另外构建。

| 命令 | 内容 | 可以加的参数（默认值） |
| --- | --- | --- |
| `make test` | 依次运行全部 `test_N` | `TESTS="9 15"` 只跑这几个（全部）；`TIMEOUT=秒数` 每个测试的时限（600）；第 2 节的功能开关，如 `RUST=0` |
| `make labtest` | lab7/lab8 的自测 | `LABS="2 5"` 只跑这几个（1 ~ 7） |
| `make crashtest` | 断电实验 | `ALL=1` 试验每一个断电点（每隔 5 次写盘取一个） |
| `make jobtest` | Ctrl-Z、`fg`、`bg` 等按键 | — |
| `make panictest` | 内核 panic | — |
| `make nettest` | 宿主机与 Astra 互传文件 | — |
| `make codetest` | 浏览器编辑器 `code` 的服务端与网页终端 | — |
| `make agenttest` | 编程助手 `astracode`，使用假的模型服务 | — |
| `scripts/fullcheck.sh` | 依次运行以上全部与 `make demo`，再加下面三项检查（`gcc-asmcheck`、`libm-check`、`python-check`）、`cargo test` 以及 `RUST=0`、`FSLOG=0` 两轮回归 | — |

只在宿主机上运行、不启动 QEMU 的：

| 命令 | 作用 |
| --- | --- |
| `make gcc-host` | 编译宿主机版的 Astra C 编译器 `target/qemu/host/gcc` |
| `make gcc-asmcheck` | 它的汇编器与 GNU as 逐字节比较 |
| `make libm-check` | C 库的浮点输入输出、数学函数与 glibc 比较 |
| `make python-host` | 编译宿主机版的 Python 解释器 `target/qemu/host/python` |
| `make python-check` | 它的输出与 CPython 比较 |
