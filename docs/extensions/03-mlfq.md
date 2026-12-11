> [← 上一章](02-pipe-shell.md) · [文档索引](../README.md) · [下一章 →](04-proc-mgmt.md)

# 3 多级反馈队列（MLFQ）调度器

## 3.1 基础版本的逻辑

基础版本的调度器在 `proc.c` 的 `proc_scheduler`，每个核运行一个：

```c
while (1) {
    intr_on();
    for (i = 0; i < N_PROC; i++) {        // 从 0 号槽位扫到 31 号
        lock(proc_list[i]);
        if (state == RUNNABLE) {
            state = RUNNING;
            swtch(调度器上下文 -> 进程上下文);   // 进程让出 CPU 后回到这里
        }
        unlock(proc_list[i]);
    }
}
```

时钟中断每 0.1 秒（`INTERVAL` = 10^6 个时钟周期，1 个“滴答”）一次，中断处理里无条件调用 `proc_yield()`，进程回到 `RUNNABLE`，调度器从下一个槽位继续扫描。
`proc_wakeup` 同样扫描全部 32 个槽位，把等待同一资源的进程改为 `RUNNABLE`。

也就是说，这是一个按槽位顺序轮转、时间片固定 0.1 秒、所有进程平等的调度器。存在的问题：

| 问题 | 说明 |
| --- | --- |
| 没有优先级 | shell 等待键盘被唤醒后，要排在占满 CPU 的进程后面，交互响应慢 |
| 唤醒不抢占 | 被唤醒的进程最快也要等当前进程用完时间片 |
| 顺序由槽位决定 | 新进程排在哪里取决于它拿到哪个空槽位，与到达先后无关 |
| O(N) 扫描 | 每次调度都要给 32 个进程逐个加锁检查 |
| 空转 | 没有可运行进程时调度器循环不停地加锁、解锁、扫描，两个核还在争同一批锁 |
| 无统计 | 看不到每个进程用了多少 CPU |

## 3.2 现在的逻辑：MLFQ 规则

| 规则 | 内容 | 目的 |
| --- | --- | --- |
| 1 | 有 4 级就绪队列（0 级最高）。总是运行最高非空队列的队头 | 优先级 |
| 2 | 同一级内先来先服务、轮流运行 | 同级公平 |
| 3 | 新进程从自己的基础级别开始（默认 0 级） | 新进程先获得较快响应 |
| 4 | 在某一级用完该级的时间片就降一级（最低到 3 级）。时间片：0 级 1 滴答、1 级 2 滴答、2 级 4 滴答、3 级 8 滴答 | 计算型进程逐渐沉到低级，并获得更长的时间片以减少切换 |
| 5 | 主动睡眠（等待 I/O、键盘、管道、`sleep`、`wait`）不改变级别；被唤醒后放在本级队列的**队头**，并重新获得一个完整时间片 | 交互型进程一直留在高级队列 |
| 6 | 每 50 个滴答（约 5 秒）把所有进程提回基础级别 | 防止低级队列的进程饿死；进程行为变化后能重新获得高优先级 |
| 7 | 有更高级别的进程就绪时，当前进程被抢占（不必等时间片用完） | 交互响应 |

一个连续占用 CPU 的进程的级别变化：0 级运行 1 滴答 → 1 级运行 2 滴答 → 2 级运行 4 滴答 → 3 级。累计 7 个滴答（约 0.7 秒）后到达最低级，此后每次运行 8 滴答，直到下一次提升。

## 3.3 数据结构

`proc_t` 中新增的调度字段（都由 `sched_lk` 保护）：

| 字段 | 说明 |
| --- | --- |
| `qnext` | 就绪队列中的下一个进程（单链表） |
| `prio` | 当前级别 |
| `base_prio` | 基础级别（由 `nice` 设置，提升时回到这里，fork 继承） |
| `slice_left` | 当前级别剩余的时间片（滴答数） |
| `cpu_ticks` | 累计占用 CPU 的滴答数 |
| `nsched` | 被调度运行的次数 |

`sched.c` 中的全局状态：

| 名称 | 说明 |
| --- | --- |
| `qhead[4]` / `qtail[4]` | 每一级就绪队列的头和尾 |
| `cpu_level[NCPU]` | 每个核上正在运行的进程的级别；空闲时为 4（`IDLE_LEVEL`），任何进程都比它优先 |
| `slice_ticks[4] = {1, 2, 4, 8}` | 各级时间片 |
| `BOOST_TICKS = 50` | 提升周期 |
| `sched_lk` | 保护以上全部内容 |

## 3.4 进程何时进入就绪队列

所有把进程改为 `RUNNABLE` 的地方都调用 `sched_make_runnable(p, reason)`：

| 事件 | 调用位置 | reason | 级别与时间片 | 排在 | 是否发 IPI |
| --- | --- | --- | --- | --- | --- |
| 创建第一个进程 | `proc_make_first` | `SCHED_NEW` | 基础级别，新时间片 | 队尾 | 是 |
| fork 出子进程 | `proc_fork` | `SCHED_NEW` | 基础级别（继承父进程），新时间片 | 队尾 | 是 |
| 被唤醒 | `proc_wakeup`、`proc_try_wakeup` | `SCHED_WAKEUP` | 级别不变，新时间片 | **队头** | 是 |
| 时间片用完或被抢占 | `proc_yield` | `SCHED_YIELD` | 由 `sched_tick` 决定（见 3.5） | 队尾 | 否 |

调度器取进程：`sched_pick` 从 0 级开始找第一个非空队列，取出队头，`nsched++`，记录 `cpu_level[本核]`。

## 3.5 关键流程

### (a) 时钟滴答：`sched_tick(p)`

每个核的时钟中断中（用户态 `trap_user.c` 和内核态 `trap_kernel.c` 都有），对正在运行的进程 `p`：

```
p->cpu_ticks++
p->slice_left--
if 时间片用完:
    p->prio = min(p->prio + 1, 3)        # 降级
    p->slice_left = slice_ticks[p->prio]
    让出 CPU (排到新级别的队尾)
else if 存在比 p->prio 更高级别的就绪进程:
    让出 CPU (级别、剩余时间片不变, 排到本级队尾)
else:
    继续运行
启动核额外计数, 每 50 次执行一次 boost()
```

`boost()`：先按 0→3 级的顺序把所有排队的进程依次取出，把全部进程的 `prio` 设为 `base_prio` 并重置时间片，再按原来的顺序重新入队。

### (b) 唤醒抢占：IPI

只靠时钟检查抢占的话，高优先级进程最多要等 0.1 秒。因此 `sched_make_runnable`（新建或唤醒时）还会在其他核中找出 `cpu_level` 比新进程级别更低（数值更大）的核，优先选空闲核，然后通过 SBI 的 IPI 扩展（`sbi_send_ipi`，扩展号 `0x735049`）向它发送处理器间中断。

对方核收到 S 模式软件中断（scause 中断号 1）后，清除 `sip.SSIP`，调用 `sched_should_preempt(p)`：如果存在更高级别的就绪进程，就 `proc_yield()`。
外设中断（scause 中断号 9，例如键盘输入唤醒了 shell）处理完之后也做同样的检查，因此本核被唤醒的进程也能立即运行。
为了接收 IPI，`timer_init` 在 `sie` 中打开了 `SSIE`。

### (c) 调度循环与空闲

```c
while (1) {
    intr_off();                 // 关中断: 防止“发现队列为空”和“wfi”之间的中断被错过
    p = sched_pick();
    if (p == NULL) {
        wfi;                    // 睡眠直到有中断 (时钟 / IPI / 外设); 中断挂起时即使关着中断 wfi 也会返回
        intr_on();              // 打开中断, 处理刚才的中断, 然后重新取进程
        continue;
    }
    intr_on();
    lock(p);  p->state = RUNNING;  swtch(...);  unlock(p);
    sched_cpu_idle();           // 进程让出 CPU, 本核暂时标记为空闲
}
```

## 3.6 并发与加锁顺序

- 队列、`cpu_level[]` 和进程里的调度字段都由 `sched_lk` 保护。
- 加锁顺序固定为“进程锁 → `sched_lk`”：`sched_make_runnable` 是在持有进程锁时调用的。
- 因此调度器不能在持有 `sched_lk` 时再去拿进程锁，否则会和上面的顺序相反而死锁。`sched_pick` 取出队头后先释放 `sched_lk`，调度器再获取进程锁。
- 这样做是安全的：进程被取出队列后，状态一直是 `RUNNABLE`，不在任何队列里，只有取出它的那个调度器会把它改成 `RUNNING`，其他代码（唤醒只处理 `SLEEPING` 的进程）不会动它。
- IPI 在释放 `sched_lk` 之后才发送。

## 3.7 新增系统调用

| 编号 | 用户态函数 | 说明 |
| --- | --- | --- |
| 40 | `sys_schedstat(pid, schedstat_t *st)` | 读取进程的 pid、状态、当前级别、基础级别、累计 CPU 滴答、调度次数；`pid = 0` 表示自己；进程不存在返回 -1 |
| 41 | `sys_nice(level)` | 把自己的基础级别设为 `level`（0~3），立即生效；之后 fork 的子进程继承；越界返回 -1 |

## 3.8 代码位置

| 函数 / 符号 | 文件 | 作用 |
| --- | --- | --- |
| `sched_make_runnable`、`sched_pick`、`sched_tick`、`sched_should_preempt`、`boost` | `src/kernel/proc/sched.c` | MLFQ 策略 |
| `proc_scheduler` | `src/kernel/proc/proc.c` | 调度循环（`#ifdef SCHED_RR` 时是基础版本的循环） |
| `proc_fork`、`proc_yield`、`proc_wakeup`、`proc_try_wakeup` | `src/kernel/proc/proc.c` | 入队位置 |
| `proc_schedstat` | `src/kernel/proc/proc.c` | 读取统计信息 |
| case 1 / 5 / 9 | `src/kernel/trap/trap_user.c`、`trap_kernel.c` | IPI、时钟、外设中断后的调度检查 |
| `sbi_send_ipi` | `src/kernel/arch/sbi.c` | 发送处理器间中断 |
| `NLEVEL`、`SCHED_NEW/WAKEUP/YIELD`、`schedstat_t` | `src/kernel/proc/type.h` | 常量与结构 |

## 3.9 测试：`test_8`

运行：`make run PROG=test_8`；对照：`make clean && make run PROG=test_8 SCHED=rr`。

功能检查（MLFQ 下实际输出全部 `[ ok ]`）：

| 检查项 | 实际结果 |
| --- | --- |
| `nice(4)` 越界被拒绝；`schedstat` 查不存在的 pid 失败 | ok |
| 新进程从 0 级开始 | ok |
| `nice(2)` 后立即处于 2 级，子进程继承基础级别 2 | ok |
| 连续占用 CPU 0.9 秒的进程降到 3 级 | 输出 `level 3, 9 ticks of CPU, scheduled 4 times`（调度 4 次，与 0→1→2→3 逐级降级一致） |
| 每次只运行一点就睡眠的进程停留在 0 级 | 输出 `level 0` |

对照实验：4 个各占满 CPU 5 秒的进程，与 1 个反复执行 `sleep(1)` 的交互进程同时运行（2 个核），记录交互进程 20 次 `sleep(1)` 的实际耗时（两次运行）：

| 调度器 | `sleep(1)` 平均耗时 | 最长耗时 | 4 个计算进程的 CPU 滴答（合计） |
| --- | --- | --- | --- |
| 基础轮转（`SCHED=rr`） | 195 ms / 180 ms | 301 ms / 300 ms | 23 28 27 23 (101) / 24 23 26 27 (100) |
| MLFQ | 100 ms / 100 ms | 100 ms / 100 ms | 23 25 26 26 (100) / 22 26 27 25 (100) |

解读：
- `sleep(1)` 本身就要等 1 个滴答（100 ms）。MLFQ 下交互进程醒来后立刻得到 CPU，没有额外等待。
- 基础轮转下，醒来的进程要排在计算进程后面，平均多等约 0.1 秒，最长多等 0.2 秒。
- 两种调度器下 CPU 总量相同（2 个核 × 5 秒 = 100 滴答），4 个计算进程分到的 CPU 也大致均等，MLFQ 没有损失吞吐和公平性。
- 轮转基线不统计调度次数（`nsched` 恒为 0）。

回归：`test_1` ~ `test_7`、`TEST=1/4/6/7` 在 MLFQ 下运行正常。

## 3.10 限制

- 时间片以 0.1 秒的时钟滴答为单位，粒度较粗。
- 所有核共享一组全局队列和一把锁；2 个核时没有问题，核数多了以后可以改为每核一组队列并做负载均衡。
- IPI 目标的选择只看各核当前进程的级别，不考虑缓存亲和性。
- `nice` 只能设置 4 个级别，没有按比例分配 CPU 的机制（如 CFS 的权重）。

---

> [← 上一章](02-pipe-shell.md) · [文档索引](../README.md) · [下一章 →](04-proc-mgmt.md)
