/*
 * 来源: 本项目原创，拓展十二（线程）。GPL v2。
 * 参考: 语义依据 Linux clone(2)、futex(2)。
 */
/*
 * 线程 (Astra拓展十二)
 *
 * 线程就是共用地址空间(mm_t)和打开文件表(files_t)的proc_t。同一进程的线程组成一个线程组:
 *   - 组长是主线程, 进程号(getpid)是组长的pid, 每个线程自己的pid就是线程号(gettid)
 *   - 线程组的状态(还活着的线程数nlive、是否正在退出)记在组长上, 由组长的lk保护
 *   - 加锁顺序: 父进程 -> 组长 -> 组内其他线程
 *
 * 生命周期:
 *   proc_clone       新线程与调用者共用mm和files, 从entry开始在给定的用户栈上运行, a0 = arg
 *   thread_exit      只结束调用者; 如果它是最后一个线程, 等于整个进程exit
 *   thread_join      等待同组的某个线程结束, 取得它的退出码并回收它
 *   exit / 致命信号  整个进程退出: 其他线程收到SIGKILL (见proc_exit)
 *
 * 没有被join的线程在结束后保持僵尸状态, 进程结束时由父进程在waitpid中一并回收。
 */
#include "mod.h"

extern proc_t proc_list[N_PROC];

/*
    创建线程: 返回新线程的tid, 失败返回-1
    entry: 用户态入口 (用户库的线程启动桩, 它调用用户函数, 返回时调用thread_exit)
    arg:   放进a0
    stack: 用户栈顶 (用户库用mmap分配)
*/
int proc_clone(uint64 entry, uint64 arg, uint64 stack)
{
    proc_t *p = myproc();
    proc_t *leader = p->leader;

    /* 先在线程组里占一个位置: 进程正在退出时不再创建线程 */
    spinlock_acquire(&leader->lk);
    if (leader->group_exiting) {
        spinlock_release(&leader->lk);
        return -1;
    }
    leader->nlive++;
    spinlock_release(&leader->lk);

    proc_t *t = proc_alloc(p->mm); // 共用地址空间, 在其中映射自己的trapframe槽位; 带锁返回
    if (t == NULL) {
        spinlock_acquire(&leader->lk);
        leader->nlive--;
        spinlock_release(&leader->lk);
        return -1;
    }

    t->leader = leader;
    t->parent = NULL;          // 父子关系只记在组长上
    t->files = p->files;
    files_get(p->files);

    /* 寄存器从调用者复制 (gp、tp等保持一致), 再换成新线程的入口、栈和参数 */
    memmove(t->tf, p->tf, sizeof(*t->tf));
    t->tf->user_to_kern_epc = entry;
    t->tf->sp = stack;
    t->tf->a0 = arg;
    fpu_save(p);               // 浮点寄存器同样从调用者复制 (舍入方式保持一致)
    t->fpu = p->fpu;

    signal_fork(p, t);         // 信号处理方式、屏蔽字、进程组
    memmove(t->name, p->name, sizeof(t->name));
    t->base_prio = p->base_prio;
    int tid = t->pid;
    t->state = RUNNABLE;
    sched_make_runnable(t, SCHED_NEW);
    spinlock_release(&t->lk);

    /*
        创建期间进程可能开始退出了: proc_exit给组里线程发SIGKILL时可能还没看到t
        在组长的锁下再检查一次 -- 要么这里看到group_exiting, 要么proc_exit的扫描看到t
    */
    spinlock_acquire(&leader->lk);
    if (leader->group_exiting) {
        spinlock_acquire(&t->lk);
        if (t->state != ZOMBIE && t->state != UNUSED)
            signal_send_locked(t, SIGKILL);
        spinlock_release(&t->lk);
    }
    spinlock_release(&leader->lk);
    return tid;
}

/* 结束调用者这一个线程; 最后一个线程结束时整个进程退出 */
void proc_thread_exit(int code)
{
    thread_finish(myproc(), code);
}

/*
    等待同组的线程tid结束, 把它的退出码写到user_addr(可以为0), 回收它
    返回tid; 没有这个线程(或者是自己、组长)返回-1; 等待期间有信号要处理返回-1
    所有join都在组长的锁下进行, 睡在 &leader->nlive 上, 线程结束时叫醒 (见thread_finish)
*/
int proc_thread_join(int tid, uint64 user_addr)
{
    proc_t *me = myproc();
    proc_t *leader = me->leader;

    spinlock_acquire(&leader->lk);
    for (;;) {
        proc_t *t = NULL;
        for (int i = 0; i < N_PROC && t == NULL; i++) {
            proc_t *q = &proc_list[i];
            if (q->pid == tid && q->leader == leader && q != leader && q != me)
                t = q;
        }
        if (t == NULL) {
            spinlock_release(&leader->lk);
            return -1;
        }

        spinlock_acquire(&t->lk);
        if (t->pid == tid && t->leader == leader && t->state == ZOMBIE) {
            int code = t->exit_code;
            proc_free(t);
            spinlock_release(&t->lk);
            spinlock_release(&leader->lk);
            if (user_addr != 0 && uvm_copyout(me->mm->pgtbl, user_addr, (uint64)&code, sizeof(code)) < 0)
                return -1;
            return tid;
        }
        spinlock_release(&t->lk);

        if (me->sig_pending & ~me->sig_blocked) { /* 有信号要处理 (me可能就是组长, 已经持有它的锁, 不能用proc_signal_pending) */
            spinlock_release(&leader->lk);
            proc_mark_interrupted();
            return -1;
        }
        proc_sleep_intr(&leader->nlive, &leader->lk);
    }
}

/*
 * futex: 在用户地址上等待/唤醒 (Fast Userspace muTEX)
 *
 * 用户态的互斥锁、条件变量平时只用原子指令操作一个整数, 不进内核; 只有需要等待时才调用futex_wait,
 * 释放锁的一方发现有人在等时调用futex_wake。内核要保证"检查值"和"睡眠"之间不会漏掉唤醒:
 * 两者都在futex_lk下进行, futex_wake也要先拿到futex_lk, 所以它要么发生在检查之前(值已经变了, 不睡),
 * 要么发生在睡下之后(能找到并叫醒它)。
 *
 * 等待者的标识是 (地址空间, 用户虚拟地址): 同一进程的线程共用地址空间, 虚拟地址相同就是同一个变量。
 * 只有一把全局锁、唤醒时扫描进程表: 进程数只有N_PROC, 足够简单。
 */
static spinlock_t futex_lk;
static char futex_chan; // 所有futex等待者都睡在这个地址上, 再用(mm, futex_addr)区分

void futex_init(void)
{
    spinlock_init(&futex_lk, "futex");
}

int futex_wait(uint64 addr, uint32 val)
{
    proc_t *p = myproc();
    uint32 cur;

    spinlock_acquire(&futex_lk);
    if (uvm_copyin(p->mm->pgtbl, (uint64)&cur, addr, sizeof(cur)) < 0) {
        spinlock_release(&futex_lk);
        return -1;
    }
    if (cur != val) { /* 值已经变了: 不睡, 让用户态重新检查 */
        spinlock_release(&futex_lk);
        return -1;
    }
    if (proc_signal_pending(p)) {
        spinlock_release(&futex_lk);
        proc_mark_interrupted();
        return -1;
    }
    p->futex_addr = addr;
    proc_sleep_intr(&futex_chan, &futex_lk); /* 被futex_wake或信号叫醒 */
    p->futex_addr = 0;
    spinlock_release(&futex_lk);
    return 0;
}

int futex_wake(uint64 addr, int n)
{
    proc_t *me = myproc();
    int woken = 0;

    spinlock_acquire(&futex_lk);
    for (int i = 0; i < N_PROC && woken < n; i++) {
        proc_t *q = &proc_list[i];
        if (q == me)
            continue;
        spinlock_acquire(&q->lk);
        if (q->state == SLEEPING && q->sleep_space == &futex_chan && q->mm == me->mm && q->futex_addr == addr) {
            q->futex_addr = 0; /* 已经被叫醒, 下一次futex_wake不再算它 */
            q->state = RUNNABLE;
            sched_make_runnable(q, SCHED_WAKEUP);
            woken++;
        }
        spinlock_release(&q->lk);
    }
    spinlock_release(&futex_lk);
    return woken;
}
