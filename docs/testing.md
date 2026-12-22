> [文档索引](README.md)

# 自动化测试与持续集成

Astra 的内核与用户程序测试运行在 QEMU 里，另有宿主机上的检查：内核自己没有"测试框架"，测试程序在 Astra 中运行，把结论打印到串口。下面的脚本负责在宿主机上启动 QEMU、模拟键盘输入、读取串口输出并判断结果，所以同一套测试既可以在本机一条命令跑完，也可以在 GitHub Actions 上自动运行。

## 1 一条命令运行

| 命令 | 内容 | 判断标准 | 本机耗时（参考） |
| --- | --- | --- | --- |
| `make test` | 依次构建并运行 `/test/test_1` ~ `test_24`（自动包含 `src/user/test` 下全部的 `test_N.c`） | initcode 打印 `test sucess` | 165 秒 |
| `make test RUST=0` | 同上，内核不含任何 Rust 代码（ELF 解析用 C 版，没有网络，跳过 `test_22`） | 同上；`test_10` 的预期失败见下文 | 152 秒 |
| `make test FSLOG=0` | 同上，文件系统不使用日志 | 同上 | 165 秒 |
| `make labtest` | lab7/lab8 的测试 `make run TEST=1~7` | 输出与 `scripts/expected/lab_N.txt` 一致 | 57 秒 |
| `make crashtest` | 断电实验（拓展九），每隔 5 次写盘取一个断电点 | 每个断电点重启后都处于完整状态，两次 `fsck` 都是 `CLEAN` | 55 秒 |
| `make crashtest ALL=1` | 断电实验，全部断电点 | 同上 | 248 秒 |
| `make jobtest` | 作业控制的按键测试（拓展十一）：启动 shell，模拟输入 Ctrl-Z、`jobs`、`ps`、`bg`、`fg`、Ctrl-C；另外检查 Tab 补全命令名 | 14 项输出检查都满足 | 17 秒 |
| `make panictest` | 用 `PANIC_TEST=1` 构建，触发四种内核 panic（普通、内核非法访问、持有 `printf` 锁、另一个核正在等锁） | 打印原因与调用栈，没有递归，之后没有任何输出 | 14 秒 |
| `make nettest` | 宿主机与 Astra 用 HTTP 互传文件（拓展十五）；需要 `python3` 和 `curl` | 18 项都通过，文件内容一致 | 8 秒 |
| `make codetest` | 浏览器编辑器 `code` 的服务端与网页终端（拓展十七、十八）；需要 `python3` 和 `curl` | 69 项都通过 | 33 秒 |
| `make agenttest` | 编程助手 `astracode`（拓展十九），使用假的模型服务，不需要密钥和联网；需要 `python3` | 67 项都通过 | 约 26 秒（2026-12-22） |
| `make demo` | 功能演示（[demo.md](demo.md)）：依次输入 9 个场景的命令；需要 `python3` | 每条命令的输出符合预期；连不上公网时跳过公网部分 | 见下 |
| `make gcc-asmcheck` | 在宿主机上比较 `/usr/bin/gcc` 的汇编器与 GNU as 生成的代码段（拓展八） | 逐字节一致 | 未单独计时 |
| `make libm-check` | 在宿主机上把 C 库的浮点输入输出和数学函数与 glibc 比较（拓展八） | 输出逐字节一致，误差不超过 1 ulp | 8 秒 |
| `make python-check` | 在宿主机上运行 Python 解释器的测试程序（拓展十六） | 输出与预期输出、与宿主机的 CPython 3.10 一致 | 4 秒 |
| `cargo test --target x86_64-unknown-linux-gnu`（在 `src/kernel/rust` 下） | Rust ELF 解析与网络协议栈的单元测试，在宿主机上运行（拓展六、拓展十五） | 全部通过 | 未单独计时 |

- 表中耗时是 2026-12-16 在开发机（32 线程，并行编译）上跑一轮的数据；`make crashtest ALL=1` 一行是 2026-12-15 的数据，之后没有重跑。`make demo` 在终端里会模拟人的打字速度，约 82 秒（2026-12-22）；输出不是终端时没有这些停顿，快得多。
- 2026-12-22 至 23 日初赛提交前，又把表中的测试（除 `make crashtest ALL=1`）完整跑了一遍，全部通过，其中 `RUST=0` 时 `test_10` 的失败项与预期一致。
- 只跑其中几个：`make test TESTS="9 15"`、`LABS="2 5" scripts/labtest.sh`。
- 每个测试的完整串口输出保存在 `test-logs/` 下（已加入 `.gitignore`），失败时先看对应的 `.log`；结尾的 `summary.txt` 是汇总。
- 这些脚本每个测试之前都会 `make clean`（`PROG`、`TEST` 等开关改变的是编译选项，make 不会自动重新编译），所以运行期间不要在同一个目录里另外构建。
- 全部通过时返回 0，否则返回 1，可以直接用在脚本和 CI 里。

## 2 脚本

| 文件 | 作用 |
| --- | --- |
| `scripts/lib.sh` | 公共函数：用命名管道代替键盘启动 QEMU（`qemu_start`），等待串口输出出现某个模式（`qemu_wait`），输入文字（`qemu_send`），发送 Ctrl-A x 退出并清理进程（`qemu_stop`） |
| `scripts/regress.sh` | 回归测试。`test_1` 等到出现 `INPUT:` 再输入一行，`test_4` 等到 `Q1:` ~ `Q4:` 再依次回答，其余测试不需要输入；看到 `test sucess` / `test fail` / 内核的 `panic!`（只匹配带感叹号的形式，避免把测试输出中的 "panicking" 误判为崩溃），或者超时（默认 600 秒）就结束 |
| `scripts/labtest.sh` | lab7/lab8 测试的输出比对，`--update` 重新生成标准输出 |
| `scripts/crashtest.sh` | 断电实验，见[第 9 章 9.8 节](extensions/09-fs-log.md) |
| `scripts/jobctl.sh` | 作业控制的按键测试，见[第 11 章 11.7 节](extensions/11-job-control.md) |
| `scripts/panictest.sh` | 内核 panic 的测试 |
| `scripts/nettest.sh` | 宿主机与 Astra 之间的 TCP 测试，见[第 15 章 15.7 节](extensions/15-network.md) |
| `scripts/codetest.sh` | 浏览器编辑器的服务端测试，见[第 17 章 17.5 节](extensions/17-code.md) |
| `scripts/wsterm.py` | 网页终端的测试客户端（WebSocket），由 `codetest.sh` 运行，见[第 18 章 18.7 节](extensions/18-pty-terminal.md) |
| `scripts/agenttest.sh`、`scripts/agent_mock.py` | 编程助手的测试与假的模型服务，见[第 19 章 19.6 节](extensions/19-astracode.md) |
| `scripts/demo.py` | 功能演示，由 `make demo` 运行；它使用单独的 `target/demo*` 目录，不执行 `make clean` |
| `scripts/fullcheck.sh` | 依次运行上面全部测试（与 CI 相同），每组一行结果 |
| `scripts/pycheck.sh` | 在宿主机上检查 Python 解释器；`--update` 用 CPython 3.10 重新生成预期输出 |
| `scripts/backtrace.sh` | 把 panic 打印的地址换成函数名和行号；`regress.sh` 遇到 panic 时自动调用 |
| `scripts/expected/lab_1.txt` ~ `lab_7.txt` | lab7/lab8 测试的标准输出 |

等待都以"输出中出现了什么"为准，而不是固定睡几秒：GitHub 的机器比本机慢，固定的等待时间在那里很容易不够。

### 预期失败

`RUST=0` 时 exec 使用 C 版本的 ELF 解析器，它不做 Rust 版本的几项格式检查，`test_10` 中 case 2、3、4、5、6、16 会 `[FAIL]`（[第 6 章](extensions/06-rust-elf.md)）。`regress.sh` 按 case 编号核对：失败的恰好是这 6 个才算通过，多一个、少一个都算失败。

### lab 测试为什么用输出比对

lab7/lab8 的测试（`TEST=1~7`）是课程框架提供的，它们不打印"通过/失败"，只打印磁盘布局、缓冲区链表和 inode 的状态，由人对照检查。拓展改造不应该改变这些输出（例如加了日志区以后，前面各区域的位置不变），所以把一次确认过的输出保存下来，之后每次与它比对。比较之前先去掉每次运行都可能不同的内容：

- OpenSBI 的横幅，以及 `cpu N is booting`——两个核谁先打印不固定；
- `rust: ...` 一行（`RUST=0` 时没有），`elapsed: N ticks`；
- 缓冲区的物理地址：它与内核的大小有关，换一个编译器版本就会变。脚本按第一次出现的顺序把它们换成 `P1`、`P2`……，这样仍然能检查"哪两个缓冲区共用同一个页"。

`scripts/expected/` 下的标准输出用当前版本生成。为了确认它们就是课程框架的原始行为，又把同样的脚本放到加日志之前的提交（`6526a51`）上运行，7 个测试全部一致；`RUST=0` 构建下也全部一致。另外手动改动一个标准输出文件中的一行，脚本报告 `DIFFERENT` 并返回 1。

## 3 持续集成（GitHub Actions）

`.github/workflows/test.yml`：每次推送 `main` 分支、提交 PR 或手动触发时，在 GitHub 的 Ubuntu 22.04 机器上运行。

- 安装 `gcc-riscv64-linux-gnu`、`qemu-system-misc`（Ubuntu 22.04 中是 QEMU 6.2，本机开发用的是 5.1）、`opensbi`，以及 Rust stable 与 `riscv64gc-unknown-none-elf` 目标；
- 分成 12 个并行的任务：`make test`、`make test RUST=0`、`make test FSLOG=0`、`make labtest`、`make crashtest`、`make jobtest`、`make panictest`、`make nettest`、`make codetest`、`make agenttest`、`make demo`，以及只在宿主机上运行的 `make gcc-asmcheck`、`make libm-check`、`make python-check` 和 `cargo test`；
- 每个任务的 `test-logs/`（`make demo` 是它的完整记录）作为 artifact 上传，失败时可以在 Actions 页面下载查看串口输出。

CI 只放在 GitHub 上。比赛平台的 GitLab 用于提交与评测，仓库里没有 `.gitlab-ci.yml`，推送到那里不会触发任何流水线。

## 4 测试发现的问题：virtio 中断处理丢失完成通知

第一次完整运行 `make test FSLOG=0` 时，`test_15` 超时：停在"两个进程同时写文件"一项。单独重复运行 8 次，有 3 次卡住；同样的测试在 `FSLOG=1` 下运行 6 次都通过。

原因在磁盘驱动的中断处理（`src/kernel/fs/virtio.c`，课程框架沿用的早期 xv6 代码）：它先处理 used 环中已完成的请求，最后才应答中断。如果在两者之间又有一个请求完成，设备为它发出的中断会被这次应答一起清掉，而它没有被处理，等待它的进程就永远睡下去。只有两个请求同时在途（两个核同时读写磁盘）时才会发生。使用日志时，写盘都由提交逐个发出，所以不容易碰到。

修复方法与新版 xv6 相同：先应答中断，再处理 used 环；应答之后才完成的请求会触发新的中断，不会丢失。修复后同一个测试连续运行 16 次全部通过，三种构建的 `make test`、`make labtest`、`make crashtest` 也全部重新通过。

## 5 测试发现的问题：`codetest` 在慢机器上偶发失败

2026-12-16 GitHub Actions 的 `browser editor server test` 有一次失败（`and leaves no process: got '3', want '1'`），本机多次运行都通过。用 `taskset -c 0,1` 把测试限制在 2 个 CPU 上可以复现。两处都是测试脚本的问题，没有进程泄漏：

| 现象 | 原因 | 修正 |
| --- | --- | --- |
| 杀掉 `code` 之后数到 3 个进程 | `sh` 在打印提示符之前回收后台任务；`code` 在那之后才结束，`ps` 里是一个僵尸，`sh` 的通知行 `[1]  Killed     code` 也被数了进去 | `ps` 之前先敲一个回车让 `sh` 回收；只数 `ps` 表格里的行 |
| 复现时另一次：`four terminals at once` 只开出 3 个 | 刚 `exit` 的终端还没清理完，仍占一个名额（[第 18 章 18.8 节](extensions/18-pty-terminal.md)） | 开新终端之前等几秒 |

修正后在 2 个 CPU 上连续运行 8 次全部通过。

同一天另一次运行里 `lab7/lab8 tests` 标红，是上传日志时连接 GitHub 超时（`ETIMEDOUT`），测试步骤本身通过，重新运行后成功。
