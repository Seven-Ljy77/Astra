/*
 * 来源: 本项目原创，拓展十二（线程）。GPL v2。
 * 参考: 互斥锁算法来自 Ulrich Drepper《Futexes Are Tricky》中的 mutex2。
 */
/*
 * 用户态线程库 (Astra拓展十二)
 *
 * 内核只提供 clone / thread_exit / thread_join / gettid 几个系统调用, 这里在它们之上包装出:
 *   thread_create(fn, arg)  用mmap分配线程栈, 创建线程运行 fn(arg); 返回线程号
 *   thread_join(tid, &ret)  等待线程结束, 取得fn的返回值, 回收它的栈
 *   thread_self()           当前线程号
 *
 * 线程栈: 每个线程 THREAD_STACK 字节, 用mmap分配 (懒分配, 用到才占物理页)。
 * 线程不能释放自己正在用的栈, 所以由join的一方munmap; 为此记下每个线程的栈地址。
 */
#include "help.h"

#define THREAD_STACK (64 * 1024)
#define THREAD_MAX   16          /* 与内核每个进程的trapframe槽位数一致 */

/* 线程号 -> 栈 的登记表; 多个线程可能同时创建、join, 用一个自旋锁保护 */
static struct {
	int used;
	int tid;
	uint64 stack;
} tbl[THREAD_MAX];
static volatile int tbl_lock;

static void tbl_acquire(void)
{
	while (__sync_lock_test_and_set(&tbl_lock, 1))
		;
}

static void tbl_release(void)
{
	__sync_lock_release(&tbl_lock);
}

/* 放在新线程栈顶的启动参数 (16字节, 栈顶保持16字节对齐) */
typedef struct {
	int (*fn)(void *);
	void *arg;
} thread_start_t;

/* 新线程从这里开始: 内核把a0设成栈顶的thread_start_t, sp设成它的下面; 用户函数返回后结束线程 */
static void thread_start(thread_start_t *s)
{
	int ret = s->fn(s->arg);
	sys_thread_exit(ret);
}

int thread_create(int (*fn)(void *), void *arg)
{
	uint64 stack = sys_mmap(0, THREAD_STACK);
	if (stack == (uint64)-1)
		return -1;

	tbl_acquire();
	int slot = -1;
	for (int i = 0; i < THREAD_MAX && slot < 0; i++)
		if (!tbl[i].used)
			slot = i;
	if (slot >= 0) {
		tbl[slot].used = 1;
		tbl[slot].tid = 0; /* 线程号在clone之后才知道 */
		tbl[slot].stack = stack;
	}
	tbl_release();
	if (slot < 0) {
		sys_munmap(stack, THREAD_STACK);
		return -1;
	}

	thread_start_t *s = (thread_start_t *)(stack + THREAD_STACK - sizeof(thread_start_t));
	s->fn = fn;
	s->arg = arg;
	int tid = sys_clone((void *)thread_start, s, s);
	tbl_acquire();
	if (tid < 0)
		tbl[slot].used = 0;
	else
		tbl[slot].tid = tid;
	tbl_release();
	if (tid < 0)
		sys_munmap(stack, THREAD_STACK);
	return tid;
}

int thread_join(int tid, int *ret)
{
	int r = sys_thread_join(tid, ret);
	if (r != tid)
		return -1;
	uint64 stack = 0;
	tbl_acquire();
	for (int i = 0; i < THREAD_MAX; i++)
		if (tbl[i].used && tbl[i].tid == tid) {
			stack = tbl[i].stack;
			tbl[i].used = 0;
		}
	tbl_release();
	if (stack != 0)
		sys_munmap(stack, THREAD_STACK);
	return tid;
}

int thread_self(void)
{
	return sys_gettid();
}

/*
 * 互斥锁 (基于futex, 算法见 Ulrich Drepper《Futexes Are Tricky》中的 mutex2)
 *   v = 0: 没有上锁    v = 1: 上锁, 没有人在等    v = 2: 上锁, 可能有人在等
 * 没有竞争时加锁、解锁各只有一条原子指令, 不进内核; 只有v = 2时解锁才调用futex唤醒一个等待者
 */
void mutex_lock(mutex_t *m)
{
	int c = __sync_val_compare_and_swap(&m->v, 0, 1);
	if (c == 0)
		return;
	/* 已经被别人持有: 标记为"有人在等"(2), 然后睡到它变化为止; 换回来的是0说明抢到了 */
	if (c != 2)
		c = __sync_lock_test_and_set(&m->v, 2);
	while (c != 0) {
		sys_futex(&m->v, FUTEX_WAIT, 2);
		c = __sync_lock_test_and_set(&m->v, 2);
	}
}

void mutex_unlock(mutex_t *m)
{
	if (__sync_fetch_and_sub(&m->v, 1) != 1) { /* 原来是2: 可能有人在等 */
		__sync_synchronize();
		m->v = 0;
		sys_futex(&m->v, FUTEX_WAKE, 1);
	}
}

/*
 * 条件变量: seq是一个计数器。等待者记下seq, 释放锁后在seq上futex_wait;
 * 如果在释放锁和睡下之间有人signal了, seq已经变化, futex_wait立即返回, 不会漏掉唤醒
 */
void cond_wait(cond_t *c, mutex_t *m)
{
	int seq = c->seq;
	mutex_unlock(m);
	sys_futex(&c->seq, FUTEX_WAIT, seq);
	mutex_lock(m);
}

void cond_signal(cond_t *c)
{
	__sync_fetch_and_add(&c->seq, 1);
	sys_futex(&c->seq, FUTEX_WAKE, 1);
}

void cond_broadcast(cond_t *c)
{
	__sync_fetch_and_add(&c->seq, 1);
	sys_futex(&c->seq, FUTEX_WAKE, 0x7fffffff);
}
