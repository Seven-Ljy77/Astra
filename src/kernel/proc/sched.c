/*
 * 来源: 本项目原创，拓展三（MLFQ 调度器）。GPL v2。
 * 参考: MLFQ 规则来自《Operating Systems: Three Easy Pieces》第 8 章。
 */
/*
 * 调度器策略: 多级反馈队列 MLFQ (Astra拓展)
 *
 * 基础版本的调度器每次从proc_list[0]扫到proc_list[N_PROC-1], 遇到RUNNABLE就运行, 时间片固定, 没有优先级。
 * 这里改成按优先级分层的就绪队列:
 *   - NLEVEL级就绪队列, 0级最高。每次调度从最高的非空队列取队头 (O(1), 不再扫描进程表)。
 *   - 每级有自己的时间片 (级别越低时间片越长): 用完时间片就降一级, 因此长时间占用CPU的进程
 *     会沉到低级队列, 不会拖慢交互进程。
 *     时间片按实际运行时间扣除: 进程开始运行和离开CPU时读time计数器, 差值就是这次用掉的时间。
 *     早先的做法是每个时钟滴答把正在运行的进程扣掉整整一个滴答, 只运行了几毫秒就睡眠的进程,
 *     如果恰好被滴答"撞上", 也会被当成用完了0级的整个时间片而降级 (test_8偶尔因此失败)。
 *   - 进程因为等待I/O而睡眠时保持原来的级别和剩余的时间片; 被唤醒后放到本级队列的队头。
 *     每次只运行一小会儿的交互进程(shell等)很久才用完一个时间片, 所以通常停留在高级队列, 响应快。
 *     时间片在同一级内累计扣除, 睡眠不会刷新它: 早先每次唤醒都给一个新的时间片, 一个进程只要在
 *     时间片用完之前睡一下, 就能永远留在0级, 比老实计算的进程多占几倍的CPU (见docs/extensions/03-mlfq.md 3.12节)。
 *   - 被更高级别的进程抢占的进程回到本级队列的队头, 接着用剩下的时间片; 用完时间片的才排到队尾。
 *   - 唤醒或新建了一个比某个核上正在运行的进程优先级更高的进程时, 向那个核(或者空闲核)发处理器间中断(IPI),
 *     对方在中断里让出CPU, 不必等到时间片用完。
 *   - 每隔BOOST_TICKS个滴答把所有进程提回它的基础级别, 防止低级队列的进程饿死。
 *   - 没有可运行进程的核执行wfi睡眠等待中断, 不再空转。
 * 编译时加 SCHED=rr 可以回到基础版本的调度器 (用于对照实验)。
 *
 * 并发: 所有队列、cpu_level[]以及proc_t里的调度字段(prio/base_prio/slice_left/slice_expired/qnext/cpu_time/nsched/run_start)
 * 由sched_lk保护。加锁顺序固定为 进程锁(p->lk) -> sched_lk, 所以调度器取到队头之后必须先放开sched_lk, 再去拿进程锁。
 */
#include "mod.h"
#include "../trap/mod.h"

extern uint64 boot_hartid;
extern proc_t proc_list[N_PROC];

#ifndef SCHED_RR

#define IDLE_LEVEL NLEVEL // cpu_level[]的取值: 核空闲 (任何可运行进程都能抢占它)

// 每级的时间片 (滴答数, 1个滴答约0.1秒); 内部按time计数器的周期数计 (1个滴答 = INTERVAL个周期)
static const int slice_ticks[NLEVEL] = {1, 2, 4, 8};
#define SLICE(l) ((int64)slice_ticks[l] * INTERVAL)

#define BOOST_TICKS 50 // 每50个滴答(约5秒)把所有进程提回基础级别

static spinlock_t sched_lk;
static proc_t *qhead[NLEVEL], *qtail[NLEVEL];
static int cpu_level[NCPU]; // 每个核上正在运行的进程所在的级别, 空闲时为IDLE_LEVEL
static int boost_count;

void sched_init(void)
{
    spinlock_init(&sched_lk, "sched_lk");
    for (int i = 0; i < NLEVEL; i++)
        qhead[i] = qtail[i] = NULL;
    for (int i = 0; i < NCPU; i++)
        cpu_level[i] = IDLE_LEVEL;
    boost_count = 0;
}

static void q_push(proc_t *p, bool at_head)
{
    int l = p->prio;
    p->qnext = NULL;
    if (qhead[l] == NULL) {
        qhead[l] = qtail[l] = p;
    } else if (at_head) {
        p->qnext = qhead[l];
        qhead[l] = p;
    } else {
        qtail[l]->qnext = p;
        qtail[l] = p;
    }
}

static proc_t *q_pop(int l)
{
    proc_t *p = qhead[l];
    qhead[l] = p->qnext;
    if (qhead[l] == NULL)
        qtail[l] = NULL;
    p->qnext = NULL;
    return p;
}

// 比级别l更高的队列里是否有等待的进程
static bool higher_waiting(int l)
{
    for (int i = 0; i < l; i++)
        if (qhead[i] != NULL)
            return true;
    return false;
}

static void send_ipi(int hart)
{
    sbi_send_ipi(1UL << hart, 0);
}

// 用完了当前级别的时间片: 降一级(已经在最低级则不变), 得到新级别的完整时间片 (持有sched_lk)
static void demote(proc_t *p)
{
    if (p->prio < NLEVEL - 1)
        p->prio++;
    p->slice_left = SLICE(p->prio);
}

/*
    进程变为RUNNABLE时加入就绪队列 (调用者持有p->lk, 并且已经把p->state设为RUNNABLE)
    SCHED_NEW:    新进程, 从基础级别开始, 排队尾
    SCHED_WAKEUP: 睡眠被唤醒, 保持级别和剩余的时间片, 排队头; 睡眠之前已经用完时间片的, 降一级并排队尾
    SCHED_YIELD:  用完时间片的(级别和时间片已经由sched_tick更新)排队尾; 被抢占的排队头, 下次接着用剩下的时间片
                  (如果被抢占也排队尾, 低级队列的进程每次被短暂抢占都会失去剩下的时间片, 让同级里刚醒来的进程占便宜)
*/
void sched_make_runnable(proc_t *p, int reason)
{
    int self = mycpuid();
    int target = -1;
    bool at_head = false;

    spinlock_acquire(&sched_lk);
    if (reason == SCHED_NEW) {
        p->prio = p->base_prio;
        p->slice_left = SLICE(p->prio);
    } else if (reason == SCHED_WAKEUP) {
        if (p->slice_left <= 0)
            demote(p); // 在两次滴答之间用完时间片、又赶在滴答之前睡眠的, 在这里补上降级
        else
            at_head = true;
    } else {
        at_head = !p->slice_expired;
    }
    p->slice_expired = false;
    q_push(p, at_head);

    // 找一个正在运行更低优先级进程(或者空闲)的核, 让它尽快来调度
    if (reason != SCHED_YIELD) {
        int worst = p->prio;
        for (int c = 0; c < NCPU; c++) {
            if (c != self && cpu_level[c] > worst) {
                worst = cpu_level[c];
                target = c;
            }
        }
    }
    spinlock_release(&sched_lk);

    if (target >= 0)
        send_ipi(target);
}

/*
    调度器取下一个要运行的进程 (调用时中断必须是关闭的)
    没有可运行的进程返回NULL, 并把这个核标记为空闲
*/
proc_t *sched_pick(void)
{
    proc_t *p = NULL;
    int self = mycpuid();

    spinlock_acquire(&sched_lk);
    for (int l = 0; l < NLEVEL; l++) {
        if (qhead[l] != NULL) {
            p = q_pop(l);
            p->nsched++;
            break;
        }
    }
    cpu_level[self] = p == NULL ? IDLE_LEVEL : p->prio;
    spinlock_release(&sched_lk);
    return p;
}

// 进程让出CPU回到调度器后, 这个核暂时不运行任何进程
void sched_cpu_idle(void)
{
    spinlock_acquire(&sched_lk);
    cpu_level[mycpuid()] = IDLE_LEVEL;
    spinlock_release(&sched_lk);
}

// 把所有进程提回基础级别, 并按原来的先后顺序重新排队 (持有sched_lk)
static void boost(void)
{
    proc_t *waiting[N_PROC];
    int n = 0;

    for (int l = 0; l < NLEVEL; l++) {
        while (qhead[l] != NULL)
            waiting[n++] = q_pop(l);
    }
    for (int i = 0; i < N_PROC; i++) {
        proc_t *p = &proc_list[i];
        p->prio = p->base_prio;
        p->slice_left = SLICE(p->prio);
    }
    for (int i = 0; i < n; i++)
        q_push(waiting[i], false);
}

/*
    时钟滴答时由正在运行的进程p所在的核调用, 返回true表示p应当让出CPU
    - 扣除上次记账以来实际运行的时间; 时间片用完则降一级并重置时间片, 让出CPU
    - 时间片没用完, 但是有更高级别的进程在等待, 也让出CPU (抢占)
*/
/* 扣除p从run_start到现在实际运行的时间 (持有sched_lk) */
static void charge(proc_t *p)
{
    uint64 now = r_time();
    int64 used = (int64)(now - p->run_start);
    p->run_start = now;
    p->cpu_time += used;
    p->slice_left -= used;
}

/* 进程开始运行: 记下起点 (调度器持有p->lk) */
void sched_run_begin(proc_t *p)
{
    spinlock_acquire(&sched_lk);
    p->run_start = r_time();
    spinlock_release(&sched_lk);
}

/*
    进程离开CPU (睡眠、让出、被抢占、退出): 扣除这次用掉的时间 (调度器持有p->lk)
    这里只扣时间不降级: p可能已经按原来的级别排进了队列。剩下的时间片(可能已经是负数)留到下一次运行时
    由sched_tick处理, 睡眠的进程则在被唤醒时处理 (sched_make_runnable)
*/
void sched_run_end(proc_t *p)
{
    spinlock_acquire(&sched_lk);
    charge(p);
    spinlock_release(&sched_lk);
}

bool sched_tick(proc_t *p)
{
    bool yield;

    spinlock_acquire(&sched_lk);
    charge(p);
    if (p->slice_left <= 0) {
        demote(p);
        p->slice_expired = true;
        yield = true;
    } else {
        yield = higher_waiting(p->prio);
    }
    cpu_level[mycpuid()] = p->prio;

    if (mycpuid() == (int)boot_hartid && ++boost_count >= BOOST_TICKS) {
        boost_count = 0;
        boost();
    }
    spinlock_release(&sched_lk);
    return yield;
}

// 外部中断/IPI之后检查: 有更高级别的进程在等待就应该让出CPU
bool sched_should_preempt(proc_t *p)
{
    spinlock_acquire(&sched_lk);
    bool r = higher_waiting(p->prio);
    spinlock_release(&sched_lk);
    return r;
}

// 修改进程的基础优先级 (nice), 立即生效
void sched_set_base_prio(proc_t *p, int level)
{
    spinlock_acquire(&sched_lk);
    p->base_prio = level;
    p->prio = level;
    p->slice_left = SLICE(level);
    cpu_level[mycpuid()] = level;
    spinlock_release(&sched_lk);
}

// 读取进程的调度统计信息
void sched_get_stat(proc_t *p, int *prio, int *base_prio, uint64 *cpu_ticks, uint64 *nsched)
{
    spinlock_acquire(&sched_lk);
    *prio = p->prio;
    *base_prio = p->base_prio;
    *cpu_ticks = p->cpu_time / INTERVAL;
    *nsched = p->nsched;
    spinlock_release(&sched_lk);
}

#else // SCHED_RR: 基础版本的调度器 (proc_scheduler遍历进程表, 每个滴答都让出CPU)

void sched_init(void) {}
void sched_make_runnable(proc_t *p, int reason) { (void)p; (void)reason; }
proc_t *sched_pick(void) { return NULL; }
void sched_cpu_idle(void) {}

void sched_run_begin(proc_t *p) { (void)p; }
void sched_run_end(proc_t *p) { (void)p; }

// 基础版本的记账方式: 每个滴答把正在运行的进程记一整个滴答 (对照实验保持原样)
bool sched_tick(proc_t *p)
{
    __sync_fetch_and_add(&p->cpu_time, INTERVAL);
    return true;
}

bool sched_should_preempt(proc_t *p) { (void)p; return false; }

void sched_set_base_prio(proc_t *p, int level)
{
    p->base_prio = level; // 轮转调度没有优先级, 只记录
    p->prio = level;
}

void sched_get_stat(proc_t *p, int *prio, int *base_prio, uint64 *cpu_ticks, uint64 *nsched)
{
    *prio = p->prio;
    *base_prio = p->base_prio;
    *cpu_ticks = p->cpu_time / INTERVAL;
    *nsched = p->nsched;
}

#endif
