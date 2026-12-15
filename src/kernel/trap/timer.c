/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab3 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 当前内核从OpenSBI进入S-mode，时钟需要通过SBI接口设置。
// S-mode不能直接访问M-mode的CLINT、mtimecmp和mstatus, 只能通过ecall请求OpenSBI代劳。

// 全局共享的时钟, 所有CPU看到的是同一份数据, 由自旋锁保护
static timer_t system_timer;

// 设置当前CPU的第一次定时事件, 并使能S-mode时钟中断
// 时钟是每个CPU独享的资源(CLINT中每个hart有自己的mtimecmp), 因此每个CPU都要调用一次
void timer_init(void)
{
    // 注意顺序: 必须先设置首次定时事件, 再打开时钟中断开关
    // 否则stimecmp中可能残留着已经过期的值, 中断会立刻触发
    sbi_set_timer(r_time() + INTERVAL);

    // 使能S-mode时钟中断 (sie中的STIE位)
    w_sie(r_sie() | SIE_STIE | SIE_SSIE); // SSIE: 接收调度器发来的IPI
}

// 系统时钟的创建, 只需要做一次(位于trap_kernel_init中)
void timer_create(void)
{
    system_timer.ticks = 0;
    spinlock_init(&system_timer.lk , "system_timer");
}

// 时钟滴答: 更新共享的滴答计数
// 多核情况下只允许CPU-0调用, 否则ticks会涨得比时钟还快
void timer_update(void)
{
    spinlock_acquire(&system_timer.lk);
    system_timer.ticks ++;
    proc_wakeup(&system_timer);
    spinlock_release(&system_timer.lk);

    // 在放开时钟锁之后再处理控制台: cons_wait持有cons.lk时会读时钟(加锁顺序 cons.lk -> 时钟锁)
    cons_timer_tick();
    net_timer_tick(); // ARP重试、带超时的接收
}

// 获取当前的滴答数
uint64 timer_get_ticks(void)
{
    spinlock_acquire(&system_timer.lk);
    uint64 ticks = (uint64)(system_timer.ticks);
    spinlock_release(&system_timer.lk);
    
    return ticks;
}

void timer_wait(uint64 ntick)
{
    spinlock_acquire(&system_timer.lk);

    uint64 start = system_timer.ticks;
    while (system_timer.ticks - start < ntick) {
        if (proc_signal_pending(myproc())) { // 有信号要处理 (例如被kill): 提前结束睡眠
            proc_mark_interrupted();         // 被停止、继续之后重新睡 ntick 个滴答
            break;
        }
        proc_sleep_intr(&system_timer, &system_timer.lk);
    }

    spinlock_release(&system_timer.lk);
}
