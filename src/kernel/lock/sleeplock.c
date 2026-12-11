/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab6 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 * 睡眠锁的做法沿用 MIT xv6（MIT License）。
 */
#include "mod.h"

// 睡眠锁初始化
void sleeplock_init(sleeplock_t *lk, char *name)
{
    spinlock_init(&lk->lock , name);
    lk->locked = 0;
    lk->name = name;
    lk->pid = 0;
}

// 检查当前进程是否持有睡眠锁
bool sleeplock_holding(sleeplock_t *lk)
{
    proc_t *p = myproc();
    if (p == NULL) // 不在进程上下文中(例如调度器), 不可能持有睡眠锁
        return false;
    bool ret = false;

    spinlock_acquire(&lk->lock);
    if (lk->locked && lk->pid == p->pid)
        ret = true;
    spinlock_release(&lk->lock);

    return ret;
}

// 当前进程尝试获取睡眠锁, 失败进入睡眠状态
void sleeplock_acquire(sleeplock_t *lk)
{
    spinlock_acquire(&lk->lock);

    while (lk->locked)
        proc_sleep(lk, &lk->lock);
    
    lk->locked = 1;
    lk->pid = myproc()->pid;
    spinlock_release(&lk->lock);
}

// 释放睡眠锁, 唤醒其他等待睡眠锁的进程
void sleeplock_release(sleeplock_t *lk)
{
    spinlock_acquire(&lk->lock);

    lk->locked = 0;
    lk->pid = 0;
    proc_wakeup(lk);

    spinlock_release(&lk->lock);
}