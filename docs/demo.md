# 功能演示

> [返回文档索引](README.md)

本文按使用顺序展示 Astra 的主要功能。文中的终端输出取自 2026-12-22 一次 `make demo` 的真实运行（记录文件 `target/demo/transcript.txt`），只调整了空行；进程号、时间、地址等每次运行会不同。截图是 2026-12-22 用 `make run` 启动后手动操作所得，命令与正文不完全相同。

## 1 自己运行一遍

```bash
make demo                  # 全部场景, 约一分半钟 (不含首次编译)
make demo SCENE=6          # 只演示一个场景
make demo SCENE="1 3 7"    # 演示几个场景
make demo RUST=0           # 没有安装 Rust 时使用, 跳过需要网络的场景 7~9
```

`make demo` 启动 QEMU，像人一样逐个按键地在 Astra 的 shell 里输入命令，并检查每条命令的输出是否符合预期；有不符合的会指出来，并以非零状态结束。它由 `scripts/demo.py` 实现，只需要 `make run` 的依赖和 python3。

- 演示使用单独的 `target/demo*` 目录，不会覆盖 `make run` 的磁盘。
- 不要求能上网：连不上公网时，场景 7 的公网部分会给出提示并跳过。
- 演示到网页时 Astra 保持运行，按提示用浏览器打开网址，看完按回车退出。端口 8000、8001 被占用时会改用空闲端口，以屏幕显示的网址为准。

| 场景 | 展示什么 | 详细说明 |
| --- | --- | --- |
| [1 系统概览](#2-系统概览) | 系统信息、磁盘布局、进程 | [拓展四](extensions/04-proc-mgmt.md) |
| [2 文件与文本工具](#3-文件与文本工具) | 文件操作、管道、重定向、`&&` | [拓展二](extensions/02-pipe-shell.md) |
| [3 进程与作业控制](#4-进程与作业控制) | 后台任务、Ctrl-Z、`bg`、`fg`、Ctrl-C | [拓展七](extensions/07-signal.md)、[拓展十一](extensions/11-job-control.md) |
| [4 编写并运行 C 程序](#5-编写并运行-c-程序) | vim、C 编译器 | [拓展八](extensions/08-gcc.md) |
| [5 编写并运行 Python 程序](#6-编写并运行-python-程序) | Python 解释器 | [拓展十六](extensions/16-python.md) |
| [6 断电恢复](#7-断电恢复) | 文件系统日志 | [拓展九](extensions/09-fs-log.md) |
| [7 网络命令](#8-网络命令) | 协议栈、域名查询、下载 | [拓展十五](extensions/15-network.md) |
| [8 网页服务器](#9-网页服务器) | httpd 与欢迎页 | [拓展十五](extensions/15-network.md) |
| [9 网页编辑器](#10-网页编辑器) | 浏览器中的编辑器与终端 | [拓展十七](extensions/17-code.md)、[拓展十八](extensions/18-pty-terminal.md) |

编程助手 `astracode` 需要使用者自己的模型服务密钥，不包含在 `make demo` 里，见[第 11 节](#11-编程助手)的截图。全部场景演示完后，终端上会显示它的试用方法。

## 2 系统概览

```
/home $ uname -a
Astra astra 1.0-contest built Dec 22 2026 17:03:57 riscv64 (2 CPUs)
/home $ uptime
up 1.7 s, 4 processes (1 running or runnable)
/home $ free
(KB)         total      used      free
kernel        4096      1060      3036
user        124072        76    123996
Mem         128168      1136    127032
buffer cache borrows 0 KB of user memory (counted as free)
page faults: 15 copy-on-write, 0 lazy allocation
/home $ df
Filesystem     1K-blocks      Used Available Use%   Inodes  IUsed   IFree Mounted on
virtio-disk       5242880      2428   5240452   0%    65536    201   65335 /
/home $ ls /
bin   dir   size=1408  inum=1
sbin  dir   size= 256  inum=22
test  dir   size=2048  inum=25
usr   dir   size= 384  inum=53
home  dir   size= 256  inum=90
dev   dir   size= 512  inum=194
/home $ ps
  PID  PPID  PGID S PRI   TIME      VSZ NAME
    1     0     1 S   0    0.0        8 (init)
    2     1     1 S   0    0.0       16 update
    3     1     3 S   0    0.0       36 sh
    9     3     9 R   0    0.0       16 ps
```

磁盘按 Linux 的目录标准布局：`/bin` 是基本命令，`/sbin` 是系统管理，`/usr` 是应用程序、头文件和库，`/home` 是用户的工作区。`ps` 中的 `update` 定期把修改写回磁盘。

![启动后依次查看系统信息](images/01-overview.png)

*启动后依次查看系统信息*

## 3 文件与文本工具

```
# 创建、复制、改名、删除
/home $ mkdir work && cd work
/home/work $ echo 'apple 3' > fruit.txt
/home/work $ echo 'pear 5' >> fruit.txt
/home/work $ cat fruit.txt
apple 3
pear 5
/home/work $ cp fruit.txt copy.txt && mv copy.txt list.txt
/home/work $ ls
fruit.txt  file  size=15  inum=202
list.txt   file  size=15  inum=203
# 管道, 以及 && : 前一条成功才执行后一条
/home/work $ ls /bin | head -n 3
cat     file  size=12984  inum=2
clear   file  size=12984  inum=3
cp      file  size=12984  inum=4
/home/work $ cat /home/demo/sort.c | grep printf | wc
6 43 331
/home/work $ rm list.txt && echo removed
removed
/home/work $ cat list.txt && echo never printed
ERROR: cat: cannot open list.txt
/home/work $ cd /home
```

`&&` 只在前一条命令成功时执行后一条：最后 `cat` 失败，所以 `never printed` 没有出现。

![另一组文件与管道操作：重定向、追加、grep、wc、head、删除](images/02-files.png)

*另一组文件与管道操作：重定向、追加、grep、wc、head、删除*

## 4 进程与作业控制

```
# 后台任务: 启动、查看、用进程号终止
/home $ sleep 100 &
[1] 25
/home $ jobs
[1]+  Running    sleep 100
/home $ ps
  PID  PPID  PGID S PRI   TIME      VSZ NAME
    1     0     1 S   0    0.0        8 (init)
    2     1     1 S   0    0.0       16 update
    3     1     3 S   1    0.1       36 sh
   25     3    25 S   0    0.0       16 sleep
   26     3    26 R   0    0.0       16 ps
/home $ kill 25
[1]  Killed     sleep 100
/home $ jobs
# 前台任务: Ctrl-Z 停止, bg 转到后台, fg 回到前台, Ctrl-C 结束
/home $ sleep 50
^Z
[1]+  Stopped    sleep 50
/home $ bg
[1]+ sleep 50 &
/home $ jobs
[1]+  Running    sleep 50
/home $ fg
sleep 50
^C
```

同一个 `sleep 50` 先被 Ctrl-Z 停止，再转到后台、回到前台，最后由 Ctrl-C 结束。按键产生的信号只发给前台进程组，所以 shell 自己和后台任务不受影响。

![作业控制：Ctrl-Z 之后 ps 中 sleep 的状态是 T（已停止），Ctrl-C 之后它从 ps 中消失](images/03-jobs.png)

*作业控制：Ctrl-Z 之后 ps 中 sleep 的状态是 T（已停止），Ctrl-C 之后它从 ps 中消失*

## 5 编写并运行 C 程序

在 Astra 里用 `vim primes.c` 编写下面的程序（`i` 进入插入模式，Esc 后输入 `:wq` 保存退出），它用筛法统计素数的个数。`make demo` 用 `cat > primes.c` 写入同样的内容。

```c
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    for (int n = 100; n <= 1000000; n *= 10) {
        char *composite = calloc(n + 1, 1);
        int count = 0;
        for (int i = 2; i <= n; i++) {
            if (composite[i])
                continue;
            count++;
            for (long j = (long)i * i; j <= n; j += i)
                composite[j] = 1;
        }
        printf("%8d: %6d primes, n/ln(n) = %.1f\n", n, count, n / log(n));
        free(composite);
    }
    return 0;
}
```

用 Astra 自己的编译器编译并运行（`-lm` 表示使用数学库）：

```
/home $ gcc primes.c -o primes -lm && ./primes
     100:     25 primes, n/ln(n) = 21.7
    1000:    168 primes, n/ln(n) = 144.8
   10000:   1229 primes, n/ln(n) = 1085.7
  100000:   9592 primes, n/ln(n) = 8685.9
 1000000:  78498 primes, n/ln(n) = 72382.4
```

![在 vim 中编写 C 程序（以 hello.c 为例）](images/04-vim-c.png)

*在 vim 中编写 C 程序（以 hello.c 为例）*

![退出 vim，用 gcc 编译并运行](images/05-gcc.png)

*退出 vim，用 gcc 编译并运行*

## 6 编写并运行 Python 程序

`vim digits.py`：

```python
from collections import Counter

def fib():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b

gen = fib()
print("fibonacci:", [next(gen) for _ in range(12)])

big = 2 ** 1000
print("2 ** 1000 has", len(str(big)), "digits")
for digit, times in Counter(str(big)).most_common(3):
    print(f"digit {digit} appears {times} times")
```

程序用到了生成器、列表推导、任意精度整数和用 Python 写的标准库：

```
/home $ python digits.py
fibonacci: [0, 1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89]
2 ** 1000 has 302 digits
digit 7 appears 35 times
digit 5 appears 35 times
digit 4 appears 35 times
```

![在 vim 中编写 Python 程序（以 hello.py 为例）](images/06-vim-python.png)

*在 vim 中编写 Python 程序（以 hello.py 为例）*

![退出 vim，用 python 运行](images/07-python.png)

*退出 vim，用 python 运行*

## 7 断电恢复

`crash N` 执行一组固定的文件操作，并在第 N 次写盘之后让内核丢弃所有写盘请求，模拟断电；脚本随即强制结束 QEMU，在宿主机上用 `fsck` 检查磁盘，再用同一块磁盘重新启动。`crash check` 检查每一组操作是否"要么完整生效，要么完全没有生效"。

**有日志（默认）**：

```
/home $ crash 60
crash: group 1 done
crash: group 2 done
crash: simulated power loss (no more disk writes)

(宿主机) $ fsck disk.img
log: committed transaction 4 with 11 blocks; checking the state after replay (the kernel replays it at the next boot)
fsck: 205 inodes, 624 blocks in use, 0 leaked inodes, 0 leaked blocks, 0 problems: CLEAN

# 用同一块磁盘重新启动
log: replayed transaction 4 (11 blocks)
/home $ crash check
crash-check: consistent, state 3

(宿主机) $ fsck disk.img
log: empty
fsck: 205 inodes, 624 blocks in use, 0 leaked inodes, 0 leaked blocks, 0 problems: CLEAN
```

断电时第 3 组操作已经提交到日志，但还没有写回原来的位置。重启时内核重放日志，这一组完整生效（`state 3`）。

**没有日志（`FSLOG=0`，与基础版本相同）**：

```
# 对照: 关闭日志 (FSLOG=0), 同样在第 60 次写盘之后断电
/home $ crash 60
crash: group 1 done
crash: group 2 done
crash: simulated power loss (no more disk writes)

(宿主机) $ fsck disk.img
log: empty
  problem: block 1683 is allocated in the bitmap but not referenced (leaked)
  problem: block 1684 is allocated in the bitmap but not referenced (leaked)
fsck: 205 inodes, 616 blocks in use, 0 leaked inodes, 2 leaked blocks, 2 problems: INCONSISTENT

# 用同一块磁盘重新启动
log: disabled (FSLOG=0)
/home $ crash check
crash-check: PARTIAL state (a=-1 l=20480 d=1 b=8192 n=-1)

(宿主机) $ fsck disk.img
log: empty
  problem: block 1683 is allocated in the bitmap but not referenced (leaked)
  problem: block 1684 is allocated in the bitmap but not referenced (leaked)
fsck: 205 inodes, 616 blocks in use, 0 leaked inodes, 2 leaked blocks, 2 problems: INCONSISTENT
```

第 3 组操作要删除 `/cr/a`，并把 `/cr/d/b` 从 8 KB 追加到 40 KB。断电后删除已经生效（`a=-1`），`b` 却仍是 8192 字节，还有 2 个磁盘块被占用却不属于任何文件。

这里只取了一个断电点；`make crashtest` 会试验一系列断电点，全部断电点的统计见[拓展九](extensions/09-fs-log.md)。

## 8 网络命令

```
/home $ ifconfig
eth0  mac 52:54:00:12:34:56
      address 10.0.2.15  netmask 255.255.255.0
      gateway 10.0.2.2  dns 10.0.2.3
      received 0 frames, sent 0 frames, dropped 0 / 0
lo    address 127.0.0.1
0 sockets in use
/home $ ping -c 3 10.0.2.2
PING 10.0.2.2 (10.0.2.2): 56 data bytes
64 bytes from 10.0.2.2: seq=1 ttl=255 time=1.902 ms
64 bytes from 10.0.2.2: seq=2 ttl=255 time=0.413 ms
64 bytes from 10.0.2.2: seq=3 ttl=255 time=0.195 ms
3 sent, 3 received, min/avg/max = 0.195 ms / 0.836 ms / 1.902 ms
# 从宿主机下载文件 (10.0.2.2 就是宿主机)
/home $ wget http://10.0.2.2:32879/hello.txt
hello.txt: 44 bytes in 0 ticks
/home $ cat hello.txt
Hello Astra, this file comes from the host.
# 访问公网
/home $ nslookup www.baidu.com
www.baidu.com  153.3.238.127
/home $ ping -c 3 www.baidu.com
PING www.baidu.com (153.3.238.127): 56 data bytes
64 bytes from 153.3.238.127: seq=1 ttl=255 time=16.416 ms
64 bytes from 153.3.238.127: seq=2 ttl=255 time=14.790 ms
64 bytes from 153.3.238.127: seq=3 ttl=255 time=14.909 ms
3 sent, 3 received, min/avg/max = 14.790 ms / 15.371 ms / 16.416 ms
```

`10.0.2.2` 是 QEMU 虚拟网络中的宿主机；`make demo` 在宿主机上临时启动一个文件服务供 `wget` 下载。

![查看网卡、ping 公网、域名查询，再用 wget 从宿主机下载文件](images/08-network.png)

*查看网卡、ping 公网、域名查询，再用 wget 从宿主机下载文件*

![宿主机一侧：用 Python 启动文件服务，收到来自 Astra 的请求](images/09-wget-host.png)

*宿主机一侧：用 Python 启动文件服务，收到来自 Astra 的请求*

## 9 网页服务器

```
/home $ httpd -p 8000 . &
[1] 40
/home $ httpd: listening on port 8000
10.0.2.2 GET /Astra.html

# 已从宿主机检查: http://localhost:8000/Astra.html 可以访问, 内容与源文件一致
```

欢迎页 `Astra.html` 由 Astra 自己的 `httpd` 经自己的 TCP 协议栈发出。页面显示系统的实时状态，还可以在网页上点击运行示例程序：Astra 用自己的编译器编译它，把输出发回网页。

![在前台运行 httpd，终端显示浏览器的每次访问](images/10-httpd-terminal.png)

*在前台运行 httpd，终端显示浏览器的每次访问*

![在 Windows 的浏览器中打开欢迎页，运行其中的 mandel.py](images/11-httpd-browser.png)

*在 Windows 的浏览器中打开欢迎页，运行其中的 mandel.py*

## 10 网页编辑器

```
/home $ code -p 8001 . &
[2] 42
/home $ code: listening on port 8001

# 已从宿主机检查: http://localhost:8001/ 可以访问, 内容与源文件一致
```

在浏览器中可以浏览目录、编辑并保存 Astra 里的文件。页面下方是真正的终端，经内核的伪终端运行 shell，可以直接编译、运行刚保存的程序。

![在前台运行 code，终端显示保存文件与打开网页终端的请求](images/12-code-terminal.png)

*在前台运行 code，终端显示保存文件与打开网页终端的请求*

![在浏览器中编辑 1.c，并在网页终端里编译运行](images/13-code-browser.png)

*在浏览器中编辑 1.c，并在网页终端里编译运行*

![输入时的自动补全](images/14-code-completion.png)

*输入时的自动补全*

## 11 编程助手

`astracode` 是 Astra 里的 AI 编程助手，配置与启动方法见[拓展十九](extensions/19-astracode.md)。下面是一次真实的使用过程，模型是 DeepSeek 的 `deepseek-flash`：让它用 C 写一个推箱子游戏。截图时还没有 `/mode` 命令，所以输入框下面没有显示当前模式。

![用中文提出要求，AI 先查看目录和头文件，每条命令运行前都要按 y 同意](images/15-astracode-ask.png)

*用中文提出要求，AI 先查看目录和头文件，每条命令运行前都要按 y 同意*

![AI 修改自己写的程序并编译；发现 Astra 没有 printf 命令，改用文件提供输入](images/16-astracode-edit.png)

*AI 修改自己写的程序并编译；发现 Astra 没有 printf 命令，改用文件提供输入*

![AI 清理临时文件，说明玩法与实现要点](images/17-astracode-done.png)

*AI 清理临时文件，说明玩法与实现要点*

![退出 astracode，运行刚写好的推箱子游戏](images/18-astracode-game.png)

*退出 astracode，运行刚写好的推箱子游戏*

![宿主机上的代理，每行是一次转发给模型服务的请求](images/19-astracode-proxy.png)

*宿主机上的代理，每行是一次转发给模型服务的请求*
