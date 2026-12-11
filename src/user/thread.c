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
