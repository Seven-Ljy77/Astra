/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 * 自旋锁与嵌套关中断（push_off/pop_off）的做法沿用 MIT xv6（MIT License）。
 */
#include "mod.h"

/*
    开关中断的基本逻辑:
    1. 多个地方可能开关中断, 因此它不是“开/关”的二元状态，而是“关 关 关 开 开 开”的stack
    2. 在第一次执行关中断时, 记录中断的初始状态为X
    3. 每次关中断, stack中的元素加1
    4. 每次开中断, stack中的元素减1
    5. 如果stack中元素清空, 将中断状态设为初始的X
*/

// 带层数叠加的关中断
void push_off(void)
{
    int old = intr_get();
    intr_off();
    cpu_t *cpu = mycpu();
    if (cpu->noff == 0)
        cpu->origin = old;
    cpu->noff++;
}

// 带层数叠加的开中断
void pop_off(void)
{
    cpu_t *cpu = mycpu();
    assert(intr_get() == 0, "pop_off: 1\n"); // 确保此时中断是关闭的
    assert(cpu->noff >= 1, "pop_off: 2\n");  // 确保push和pop的对应
    cpu->noff--;
    if (cpu->noff == 0 && cpu->origin == 1) // 只有所有push操作都被抵消且原来状态是开着时
        intr_on();
}


// 自选锁初始化
void spinlock_init(spinlock_t *lk, char *name)
{
    lk->locked = false;
    lk->name = name;
    lk->cpuid = -1; // -1 表示没有持有者，0 是有效 CPU 编号。
}

// 是否持有自旋锁
bool spinlock_holding(spinlock_t *lk)
{
    return (lk->locked && lk->cpuid == r_tp());
}

// 获取自选锁
void spinlock_acquire(spinlock_t *lk)
{
    push_off();

    // 同一个CPU重复获取同一把锁只会死等自己, 直接报错便于定位
    assert(!spinlock_holding(lk), "spinlock_acquire: already held by this cpu");

    while (__sync_lock_test_and_set(&(lk->locked) , 1) != 0)
        panic_check(); // 持有者可能已经因为panic停下, 不再等
    // 这个函数只会强行写入1 , 然后返回旧值 , 如果旧值为 0 说明原本锁空成功上锁

    __sync_synchronize();

    lk->cpuid = r_tp();
}

// 释放自旋锁
void spinlock_release(spinlock_t *lk)
{
    assert(spinlock_holding(lk), "spinlock_release: lock not held"); // 释放没有持有的锁一定是bug

    lk->cpuid = -1; // -1 表示没有持有者，0 是有效 CPU 编号。

    __sync_synchronize();

    __sync_lock_test_and_set(&(lk->locked) , 0);  // 如果旧值为 1 说明原本上锁成功解锁

    pop_off();
}