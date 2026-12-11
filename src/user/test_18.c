/*
	测试十八 (Astra拓展十二) 线程
	创建与join、共享地址空间与文件表、线程号与进程号、exit结束整个进程、没有join的线程由进程结束时回收、
	最后一个线程的退出码、地址空间并发修改(缺页、brk、mmap)、futex互斥锁、TLB一致性、并行加速、
	信号与作业控制、fork与exec
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 进程表中正在使用的槽位数 */
static int nproc_used(void)
{
	procinfo_t info;
	int n = 0;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if (info.pid != 0)
			n++;
	return n;
}

static int find_proc(int pid, procinfo_t *out)
{
	for (uint32 slot = 0; sys_procinfo(slot, out) == 0; slot++)
		if (out->pid == pid)
			return 1;
	return 0;
}

/* ---------- 1. 创建与join ---------- */
static volatile int shared_counter;
static int ids[4];

static int square(void *arg)
{
	int x = (int)(uint64)arg;
	return x * x;
}

static int record_ids(void *arg)
{
	int i = (int)(uint64)arg;
	ids[i] = thread_self();
	__sync_fetch_and_add(&shared_counter, 1);
	return (int)sys_getpid();
}

/* ---------- 2. exit结束整个进程 ---------- */
static int spin_forever(void *arg)
{
	volatile int x = 0;
	while (1)
		x++;
	return 0;
}

static int exit_whole(void *arg)
{
	sys_sleep(2);
	sys_exit(42);
	return 0;
}

static int sleep_then_ret(void *arg)
{
	sys_sleep((uint32)(uint64)arg);
	return 9;
}

void main(int argc, char *argv[])
{
	/* 1. 创建4个线程, join取得返回值 */
	int tid[4], ret[4];
	int ok = 1;
	for (int i = 0; i < 4; i++)
		tid[i] = thread_create(square, (void *)(uint64)(i + 3));
	for (int i = 0; i < 4; i++)
		ok = ok && tid[i] > 0 && thread_join(tid[i], &ret[i]) == tid[i] && ret[i] == (i + 3) * (i + 3);
	check(ok, "4 threads return their results through join");

	/* 线程号各不相同, 进程号相同, 全局变量共享 */
	int pid = (int)sys_getpid();
	ok = 1;
	for (int i = 0; i < 4; i++)
		tid[i] = thread_create(record_ids, (void *)(uint64)i);
	for (int i = 0; i < 4; i++)
		ok = ok && thread_join(tid[i], &ret[i]) == tid[i] && ret[i] == pid && ids[i] == tid[i] && ids[i] != pid;
	check(ok && shared_counter == 4, "threads share globals, getpid is the same, gettid differs");
	check(sys_gettid() == pid, "main thread's tid is the pid");

	procinfo_t info;
	tid[0] = thread_create(sleep_then_ret, (void *)(uint64)5);
	check(find_proc(tid[0], &info) && info.tgid == pid, "procinfo shows the thread with tgid = pid");
	thread_join(tid[0], &ret[0]);
	check(thread_join(tid[0], &ret[0]) == -1 && thread_join(pid, &ret[0]) == -1,
		"joining a reaped thread or the main thread fails");

	/* 2. 一个线程调用exit: 其他线程(包括死循环的)都结束, 父进程得到退出码 */
	int before = nproc_used();
	int child = (int)sys_fork();
	if (child == 0) {
		thread_create(spin_forever, 0);
		thread_create(spin_forever, 0);
		thread_create(exit_whole, 0);
		spin_forever(0);
	}
	uint32 st = 0;
	check(sys_waitpid(child, &st, 0) == child && st == 42, "exit in one thread ends the whole process (status 42)");
	check(nproc_used() == before, "all threads of the exited process are freed");

	/* 3. 没有join的线程: 主线程先thread_exit, 最后一个线程结束时进程结束, 退出码是它的 */
	child = (int)sys_fork();
	if (child == 0) {
		thread_create(sleep_then_ret, (void *)(uint64)5);
		thread_create(sleep_then_ret, (void *)(uint64)8);
		sys_thread_exit(1);
	}
	st = 0;
	check(sys_waitpid(child, &st, 0) == child && st == 9, "process ends when its last thread exits, with that thread's code");
	check(nproc_used() == before, "unjoined threads are freed with the process");

	/* 4. kill整个进程 */
	child = (int)sys_fork();
	if (child == 0) {
		thread_create(spin_forever, 0);
		thread_create(spin_forever, 0);
		spin_forever(0);
	}
	sys_sleep(3);
	sys_kill(child, SIGKILL);
	st = 0;
	check(sys_waitpid(child, &st, 0) == child && st == 128 + SIGKILL && nproc_used() == before,
		"SIGKILL to the process ends all its threads");

	if (fails == 0)
		fprintf(STDOUT, "all checks passed\n");
	else
		fprintf(STDOUT, "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
