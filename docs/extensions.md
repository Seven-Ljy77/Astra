# 拓展功能说明

本文档说明在基础版本 `base-lab9` 之上增加的两部分功能。所有数据均来自 QEMU（virt，2 核）上的真实运行。

## 1 写时复制 fork 与懒分配

### 1.1 动机
基础版本的 `fork` 会立即复制父进程的全部页面，`brk/mmap` 也立即分配物理页。大进程 `fork` 之后通常马上 `exec`，复制的页面被白白丢弃；
申请了很大却只用一部分的内存也会浪费物理页。

### 1.2 设计
| 模块 | 文件 | 内容 |
| --- | --- | --- |
| 页引用计数 | `src/kernel/mem/pmem.c` | 每个用户物理页有引用数（`page_ref[]`，由用户区域锁保护）；`pmem_alloc` 置 1，`pmem_ref_inc` 加 1，`pmem_free` 减 1，减到 0 才回收。引用计数同时能检测重复释放，因此用户页回收改为 O(1) 头插。 |
| 写时复制 | `src/kernel/mem/uvm.c` `copy_range` | `fork` 只复制页表：可写页面在父子两边都去掉 `PTE_W` 并打上 `PTE_COW`（使用 RSW 保留位），引用数加 1；只读页面直接共享；尚未分配的页面跳过。 |
| 缺页处理 | `uvm_fault` | 统一入口。页存在且是 COW 页、访问是写：若引用数为 1 直接恢复可写，否则分配新页复制后替换（`cow_break`）；页不存在而地址在堆（`< heap_top`）、mmap 区域或栈增长范围内：分配清零页（懒分配）；其余视为非法访问。内存不足返回 -1，进程被终止而不是内核 panic。 |
| 懒分配 | `sys_brk`、`uvm_mmap` | 只调整边界/登记区域，不分配物理页；申请页数超过全部空闲页时提前拒绝。 |
| 陷入处理 | `src/kernel/trap/trap_user.c` | load/store page fault 调用 `uvm_fault`，成功则返回用户态重新执行指令。 |
| 内核访问用户内存 | `user_va_to_pa` | `copyin/copyout` 遇到未分配或 COW 页同样走 `uvm_fault` 后重试，所以 `read/write` 等系统调用对懒分配页和 COW 页行为正确。 |
| 统计 | `sys_memstat` | 返回空闲页数、累计 COW 缺页数、懒分配缺页数，供测试和性能对照使用。 |

编译选项 `EAGER_FORK=1`（`make run EAGER_FORK=1`）让 `fork` 回到基础版本的立即复制方式，用于对照实验。

### 1.3 测试：`test_6`
`make run PROG=test_6`，检查项包括：brk/mmap 不占用物理页；访问 100 页恰好分配 100 页；懒分配页读出为 0；
内核（`read /dev/zero`）写入未分配页；fork 后子进程读取不复制页面；子进程写 10 页恰好复制 10 页（10 次 COW 缺页）；
子进程退出后私有副本全部归还；父进程先写、子进程仍看到 fork 时刻的数据；内核代表子进程写 COW 页不影响父进程。
实际输出为全部 `[ ok ]` 与 `all checks passed`。

### 1.4 性能对照
占用 2048 个已访问页（8MB）的进程执行一次 `fork`（`rdtime` 计时，两次运行）：

| 方式 | fork 耗时 | fork 消耗的用户页 |
| --- | --- | --- |
| 写时复制（本版本） | 968 us / 901 us | 1（子进程页表相关） |
| 立即复制（`EAGER_FORK=1`） | 5052 us / 4236 us | 2056 |

QEMU 下为模拟时钟，数值只用于相对比较。

## 2 管道、重定向与用户态 shell

### 2.1 新增系统调用
| 编号 | 名称 | 说明 |
| --- | --- | --- |
| 35 | `memstat` | 内存统计（见上） |
| 36 | `pipe(fds[2])` | 创建管道，`fds[0]` 读端、`fds[1]` 写端 |
| 37 | `dup2(old, new)` | 复制描述符到指定编号（已打开则先关闭），用于重定向 |
| 38 | `getcwd(buf, len)` | 返回工作目录绝对路径 |

另外控制台支持 Ctrl-D 作为 EOF，用户态可读取 `time` 寄存器（`scounteren`）。

### 2.2 管道实现（`src/kernel/fs/pipe.c`）
- 一个管道占一页内核内存：4000 字节环形缓冲区 + 自旋锁 + 读写端开关标志。读写两端是两个 `file_t`（新增 `FILE_TYPE_PIPE`），
  所以 `read/write/close/dup/dup2/fork` 继承与 `exit` 自动关闭都复用文件层逻辑。
- 同步：缓冲区空且仍有写端则读者睡眠；写满且仍有读端则写者睡眠；两端各自关闭时唤醒对方。写端全部关闭后读到 EOF（返回 0）；
  读端全部关闭后写入返回已写字节数，避免永久阻塞。两端都关闭后释放页面。
- 管道上的 `lseek/fstat/get_dentries` 返回错误。

### 2.3 用户程序
`src/user/` 下新增 `sh`（管道 `|`、重定向 `<` `>` `>>`、内置 `cd/pwd/exit`、提示符显示当前工作目录、逐行读标准输入）以及 `ls cat echo grep wc mkdir rm clear`。
所有程序自动随磁盘镜像写入根目录；shell 对不含 `/` 的命令在根目录查找。运行：`make run`（默认进入 shell），然后在控制台输入命令，Ctrl-D 退出。

### 2.4 测试
- `test_7`：管道基本传输与 EOF；100000 字节穿过 4000 字节缓冲区（校验内容）；无读者写入不阻塞；`dup2` 重定向；`fstat` 被拒绝；
  非法 `dup2`；`getcwd` 与过小缓冲区。实际输出全部 `[ ok ]`、`all checks passed`。
- shell 在 QEMU 中实际执行了 `echo hello world`、`mkdir d`、`cd d`、`pwd`（输出 `/d`）、`echo abc > f`、`echo def >> f`、`cat f`（输出 abc、def 两行）、
  `cat f | wc`（输出 `2 2 8`）、`cat < f | grep de`（输出 def）、`ls | grep test_ | wc`（输出 `6 24 180`）。
- 回归：`test_1`、`test_2`、`test_3`、`test_4`、`test_5`、`test_6`、`test_7` 在 QEMU 中均正常结束。

## 3 引用说明
管道的缓冲区环形结构、睡眠/唤醒的整体思路与 MIT xv6 的 pipe 相似（本实现自行编写，字节计数、`file_t` 集成与关闭语义有所不同）；
COW 的 PTE 标记方式为通用做法。其余为本项目原创。
