> [文档索引](README.md)

# 教学使用指南

Astra 来自一门操作系统课程的实验（ECNU-OSLAB-2026），基础版本就是学生完成 9 次实验后的内核。在此之上的每一项拓展都对应课本里的一个主题，并且保留了回到旧做法的编译开关。所以它可以作为讲课的演示环境，也可以作为课后练习的起点。

本文给出三种用法：按主题阅读源码、用对照开关做课堂实验、在已知的限制上布置练习。

## 1 环境与基本操作

```bash
make run                     # 编译并启动, 进入 shell
make run PROG=test_8         # 直接运行某个测试程序
make debug                   # 启动 QEMU 并等待 gdb 连接 (另开终端运行 gdb-multiarch -x .gdbinit)
make test                    # 回归测试, 约 3 分钟
```

QEMU 中按 `Ctrl-A X` 退出。切换编译开关之前要先 `make clean`。

## 2 按主题阅读

每一章都按"基础版本原来怎么做 → 存在什么问题 → 现在怎么做 → 关键流程 → 代码在哪里 → 怎么测试 → 限制"的顺序写，可以和源码对照着读。建议先读 [architecture.md](architecture.md) 了解模块分层，再按课程进度选读：

| 课程主题 | 先读的文档 | 再读的源码（从这里开始） |
| --- | --- | --- |
| 启动、特权级、SBI | [labs.md](labs.md) lab1~lab2 | `boot/entry.S`、`boot/start.c`、`arch/sbi.c` |
| 中断、系统调用、用户态与内核态切换 | [architecture.md](architecture.md) 第 4 节 | `trap/trampoline.S`、`trap/trap_user.c`、`syscall/syscall.c` |
| 虚拟内存、缺页 | [第 1 章](extensions/01-cow-lazy.md) | `mem/uvm.c` 的 `uvm_fault`、`cow_break` |
| 内存耗尽与错误处理 | [第 10 章](extensions/10-oom.md) | `mem/kvm.c` 的 `vm_mappages`、`mem/pmem.c` 的回收函数 |
| 进程、调度 | [第 3 章](extensions/03-mlfq.md) | `proc/sched.c`（MLFQ 全部规则在一个文件里）、`proc/proc.c` 的 `proc_scheduler` |
| 进程间通信 | [第 2 章](extensions/02-pipe-shell.md)、[第 7 章](extensions/07-signal.md) | `fs/pipe.c`、`proc/signal.c` 的 `signal_deliver` |
| 作业控制、终端 | [第 11 章](extensions/11-job-control.md)、[第 18 章](extensions/18-pty-terminal.md) | `proc/signal.c`、`lib/console.c`、`lib/pty.c`、`user/bin/sh.c` 的 `wait_fg` |
| 线程、同步、多核 | [第 12 章](extensions/12-threads.md) | `mem/mm.c`、`proc/thread.c`（futex）、`user/lib/thread.c`（互斥锁与条件变量） |
| 文件系统、崩溃一致性 | [第 9 章](extensions/09-fs-log.md)、[第 13 章](extensions/13-fs-semantics.md) | `fs/log.c`（全部日志逻辑约 300 行）、`fs/dentry.c` |
| 程序加载、ELF | [第 6 章](extensions/06-rust-elf.md) | `rust/src/elf.rs`、`proc/exec.c` |
| 解释器、垃圾回收 | [第 16 章](extensions/16-python.md) | `user/python/gc.c`、`vm.c` 的 `exec` |
| 编译与链接 | [第 8 章](extensions/08-gcc.md) | `user/gcc/` 各模块，从 `main.c` 开始 |

每个源码文件开头都注明了它来自课程框架还是本项目新增（见 [design.md 第 3 节](design.md#3-引用来源与授权)）。对照课程框架的原始版本，可以看出实验中完成了哪些部分。

## 3 课堂实验：对照开关

下表每一行都是一个可以在课堂上现场运行的对比：先用默认构建运行一次，`make clean` 后加上开关再运行一次。"预期现象"一栏是文档中记录的实测结果。

| 主题 | 命令 | 观察什么 | 预期现象 |
| --- | --- | --- | --- |
| 写时复制 | `make run PROG=test_6`，再加 `EAGER_FORK=1` | 输出中 fork 的耗时与消耗的用户页 | 写时复制约 0.9 ms、1 页；立即复制约 4~5 ms、2056 页（[第 1 章](extensions/01-cow-lazy.md)） |
| 调度与响应时间 | `make run PROG=test_8`，再加 `SCHED=rr` | 交互进程 `sleep(1)` 的平均与最长耗时 | MLFQ 平均、最长都是 100 ms；轮转平均 160~205 ms（各次运行有波动）、最长 300 ms（[第 3 章](extensions/03-mlfq.md)） |
| 崩溃一致性 | `make crashtest`；`scripts/crashtest.sh 0 out` | 每个断电点重启后 `fsck` 的结论 | 有日志时 0 个断电点不一致；直接写盘时 127 个中 112 个不一致（[第 9 章](extensions/09-fs-log.md)） |
| 日志的写盘次数 | `make run`，在 shell 中运行 `fsbench`；再加 `FSLOG=0` | 每项工作负载的写盘次数与耗时 | 写 1MB 文件：日志 550 次、直接写盘 1276 次（[第 9 章](extensions/09-fs-log.md)） |
| 磁盘缓冲区借用户页 | `make run`，在 shell 中运行 `fsbench`；再加 `NO_BORROW=1` | 最后一项 `read an 8MB file twice` | 不借页要读盘约 4100 次，借页后 0 次（[第 10 章](extensions/10-oom.md)） |
| TLB 一致性 | `make run PROG=test_18`，再加 `NO_SHOOTDOWN=1`，多运行几次 | 第 7 项检查与内核输出 | 刷新时总能通过；不刷新时会出现写入已释放页面（第 7 项失败），甚至内核空闲链表被破坏而 panic（[第 12 章](extensions/12-threads.md)） |
| 输入校验 | `make run PROG=test_10`，再加 `RUST=0` | 18 个畸形 ELF 用例 | Rust 版全部拒绝；C 版有 6 个用例处理不当（[第 6 章](extensions/06-rust-elf.md)）。`RUST=0` 会去掉全部 Rust 代码，所以同时没有网络 |
| 竞争条件 | `make run PROG=test_18` | "without a mutex" 一行 | 4 个线程各加 100 万次，不加锁只保留约一半，且每次不同（[第 12 章](extensions/12-threads.md)） |
| 并行 | `make run PROG=test_18` | "one thread / two threads" 一行 | 两个线程约用一半时间：QEMU 的两个核由宿主机的两个线程模拟 |

另外有几个适合在 shell 里现场演示的操作（`make run` 之后）：

- `vim hello.c`，写完后 `gcc hello.c -o hello`，再运行 `./hello`：在自己的内核里编辑、编译、运行 C 程序（[第 8 章](extensions/08-gcc.md)）。
- 运行一个长时间的命令，按 Ctrl-Z 停止，`jobs` 查看，`bg` 放到后台，`fg` 调回前台，Ctrl-C 结束（[第 11 章](extensions/11-job-control.md)）。
- `ping 10.0.2.2`、`nslookup 域名`、`ifconfig`；`tftp 10.0.2.2 文件名` 从宿主机下载文件；用 `make run` 启动并在 Astra 里运行 `httpd / &`，可以用宿主机的浏览器打开 `http://localhost:8000/`；用 `make run PCAP=1` 启动时，收发的每一帧记录在 `target/net.pcap`，可以用 Wireshark 逐字段查看（[第 15 章](extensions/15-network.md)）。
- `python` 进入交互模式；`python /home/demo/mandel.py`、`cat 文件 | python /home/demo/words.py`（[第 16 章](extensions/16-python.md)）。
- `ps`、`free`、`df` 查看进程、内存和磁盘（[第 4 章](extensions/04-proc-mgmt.md)）。

## 4 练习题

每一章最后的"限制"一节都列出了没有实现的部分。它们大多适合作为课后练习：问题明确，相关代码集中，并且有现成的测试可以扩展。下面挑出一些，按难度排列：

| 难度 | 练习 | 从哪里入手 | 怎么验证 |
| --- | --- | --- | --- |
| 低 | 给线程栈加保护页：栈溢出时缺页，而不是写坏相邻的 mmap 区域 | `user/lib/thread.c` 的 `thread_create`；`mem/uvm.c` 的 mmap | 在 `test_18` 中加一个递归过深的线程，检查进程被终止 |
| 低 | 实现 `thread_detach`：分离的线程结束后立即回收，不再等进程结束 | `proc/thread.c`、`proc/proc.c` 的 `thread_finish` | 创建并分离大量线程，用 `procinfo` 检查进程表没有被占满 |
| 中 | 让非主线程也能 `exec`：接管组长的 pid 和父子关系 | `proc/proc.c` 的 `thread_exec_prepare` | 父进程用 `waitpid` 等到的应是 exec 之后的程序 |
| 中 | 每核一组就绪队列，加上负载均衡 | `proc/sched.c` | `test_8` 的数据在两种实现下对比 |
| 中 | futex 按地址哈希分桶，唤醒时不再扫描整个进程表 | `proc/thread.c` 的 `futex_wake` | `test_18` 的互斥锁测试计时对比 |
| 中 | TLB 刷新只发给运行过这个地址空间的核，并使用 ASID | `mem/mm.c` 的 `mm_tlb_shootdown` | `test_18` 第 7 项仍然通过；可以统计 IPI 次数 |
| 高 | 删除目录项后归还目录末尾的空块（现在目录只增不减） | `fs/dentry.c`、`fs/inode.c` | 建几百个文件再删掉，用 `ls` 看目录的 `size` 是否变小；`make fsck` 仍然 `CLEAN` |
| 高 | fork 时立即复制被钉住的页面，修正第 12 章记录的 `read` 与 `fork` 并发问题 | `mem/pmem.c` 的引用计数、`mem/uvm.c` 的 `uvm_copy_pgtbl` | 构造一个线程 `read` 时另一个线程 `fork` 的测试 |

做练习时，先 `make test` 确认所有测试通过，改完后再跑一次，就能发现改动是否破坏了别的功能。

---

> [文档索引](README.md)
