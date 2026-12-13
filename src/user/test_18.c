/*
 * 来源: 本项目原创，拓展十二的测试。GPL v2。
 */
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

/* ---------- 5. 互斥锁、条件变量 ---------- */
#define INC_PER_THREAD 20000
static mutex_t mtx;
static int locked_count;
static volatile int racy_count;

static int inc_locked(void *arg)
{
	for (int i = 0; i < INC_PER_THREAD; i++) {
		mutex_lock(&mtx);
		locked_count++;
		mutex_unlock(&mtx);
	}
	return 0;
}

#define RACY_PER_THREAD 1000000
static int inc_racy(void *arg)
{
	for (int i = 0; i < RACY_PER_THREAD; i++)
		racy_count = racy_count + 1; /* 读-改-写不是原子的, 两个核同时做会丢失更新 */
	return 0;
}

/* 有界缓冲区: 2个生产者各放入1..N, 2个消费者取出求和 */
#define QCAP 4
#define NITEM 500
static int queue[QCAP], qhead, qcount;
static mutex_t qlock;
static cond_t not_full, not_empty;

static int producer(void *arg)
{
	for (int i = 1; i <= NITEM; i++) {
		mutex_lock(&qlock);
		while (qcount == QCAP)
			cond_wait(&not_full, &qlock);
		queue[(qhead + qcount) % QCAP] = i;
		qcount++;
		cond_signal(&not_empty);
		mutex_unlock(&qlock);
	}
	return 0;
}

static int consumer(void *arg)
{
	int sum = 0;
	for (int i = 0; i < NITEM; i++) {
		mutex_lock(&qlock);
		while (qcount == 0)
			cond_wait(&not_empty, &qlock);
		sum += queue[qhead];
		qhead = (qhead + 1) % QCAP;
		qcount--;
		cond_signal(&not_full);
		mutex_unlock(&qlock);
	}
	return sum;
}

/* ---------- 6. 并发缺页 ---------- */
#define TOUCH_PAGES 512
static char *touch_base;

static int touch_pages(void *arg)
{
	int k = (int)(uint64)arg;
	/* 两个线程交替访问同一片懒分配的区域, 每页里各写自己的字节 */
	for (int i = 0; i < TOUCH_PAGES; i++)
		touch_base[(uint64)i * PGSIZE + k] = (char)(i + k);
	return 0;
}

/* ---------- 7. TLB一致性 ---------- */
static volatile int *victim;
static volatile int writer_started;

static int keep_writing(void *arg)
{
	writer_started = 1;
	for (int i = 1;; i++)
		*victim = i;
	return 0;
}

/* ---------- 11. 一个线程阻塞在read上, 另一个线程close同一个fd ---------- */
static uint32 close_fds[2];
static char close_buf[8];

static int blocked_reader(void *arg)
{
	return (int)sys_read(close_fds[0], sizeof(close_buf), close_buf);
}

/* ---------- 12~14. 与close、mmap并发的系统调用 ---------- */
static volatile int stop_bg;

/* 不停地关闭3、4号fd: 子进程里pipe、open、dup分配到的正是它们 */
static int close_loop(void *arg)
{
	while (!stop_bg) {
		sys_close(4);
		sys_close(3);
	}
	return 0;
}

/* 反复映射、写入、撤销同一页 */
#define FORK_VA (MMAP_BEGIN + 8000ul * PGSIZE)
static int map_loop(void *arg)
{
	while (!stop_bg) {
		if (sys_mmap(FORK_VA, PGSIZE) == FORK_VA) {
			*(volatile int *)FORK_VA = 0xab;
			sys_munmap(FORK_VA, PGSIZE);
		}
	}
	return 0;
}

/* ---------- 8. 并行加速 ---------- */
static uint64 work(uint64 n)
{
	uint64 x = 1;
	for (uint64 i = 0; i < n; i++)
		x = x * 6364136223846793005ul + 1442695040888963407ul;
	return x;
}

#define WORK_N 4000000000ul
static volatile uint64 work_sink;

static int half_work(void *arg)
{
	work_sink += work(WORK_N / 2);
	return 0;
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

	/* 5. futex、互斥锁、条件变量 */
	static volatile int fword = 5;
	check(sys_futex(&fword, FUTEX_WAIT, 6) == -1, "futex_wait returns at once when the value differs");
	check(sys_futex(&fword, FUTEX_WAKE, 1) == 0, "futex_wake with no waiters wakes 0");

	for (int i = 0; i < 4; i++)
		tid[i] = thread_create(inc_locked, 0);
	for (int i = 0; i < 4; i++)
		thread_join(tid[i], 0);
	check(locked_count == 4 * INC_PER_THREAD, "4 threads x 20000 increments under a mutex: no update lost");
	for (int i = 0; i < 4; i++)
		tid[i] = thread_create(inc_racy, 0);
	for (int i = 0; i < 4; i++)
		thread_join(tid[i], 0);
	fprintf(STDOUT, "       without a mutex: %d of %d increments survived\n", racy_count, 4 * RACY_PER_THREAD);

	int p1 = thread_create(producer, 0), p2 = thread_create(producer, 0);
	int c1 = thread_create(consumer, 0), c2 = thread_create(consumer, 0);
	int s1 = 0, s2 = 0;
	thread_join(p1, 0);
	thread_join(p2, 0);
	thread_join(c1, &s1);
	thread_join(c2, &s2);
	check(s1 + s2 == 2 * (NITEM * (NITEM + 1) / 2) && qcount == 0, "bounded buffer with condition variables: 2 producers, 2 consumers, sums match");

	/* 6. 两个线程同时在同一片懒分配的区域里缺页 */
	uint64 base = sys_brk(0);
	base = (base + PGSIZE - 1) / PGSIZE * PGSIZE;
	sys_brk(base + TOUCH_PAGES * PGSIZE);
	touch_base = (char *)base;
	tid[0] = thread_create(touch_pages, (void *)1);
	tid[1] = thread_create(touch_pages, (void *)2);
	thread_join(tid[0], 0);
	thread_join(tid[1], 0);
	ok = 1;
	for (int i = 0; i < TOUCH_PAGES; i++)
		ok = ok && touch_base[(uint64)i * PGSIZE + 1] == (char)(i + 1) && touch_base[(uint64)i * PGSIZE + 2] == (char)(i + 2);
	check(ok, "concurrent lazy-allocation faults on the same 512 pages keep both threads' data");

	/* 7. munmap之后, 另一个核上的线程不能继续写原来的页面 */
	child = (int)sys_fork();
	if (child == 0) {
		uint64 m = sys_mmap(0, PGSIZE);
		victim = (volatile int *)m;
		*victim = 0;
		thread_create(keep_writing, 0);
		while (!writer_started)
			;
		sys_sleep(1);
		sys_munmap(m, PGSIZE);
		/*
			刚释放的物理页最先被重新分配: 新映射很可能拿到同一个物理页。
			新映射要2页, 放不进刚空出的1页, 虚拟地址一定不同 -- 写到它里面的只能是旧的TLB项
		*/
		volatile int *fresh = (volatile int *)sys_mmap(0, 2 * PGSIZE);
		if ((uint64)fresh == m)
			sys_exit(3);
		*fresh = 0;
		for (volatile int i = 0; i < 2000000; i++)
			;
		sys_exit(*fresh != 0 ? 2 : 0); /* 2: 旧映射还在被写 */
	}
	st = 0;
	sys_waitpid(child, &st, 0);
	check(st != 2, "after munmap the other thread faults instead of writing the freed page");
	fprintf(STDOUT, "       (the process ended with status %d)\n", (int)st);

	/* 8. 两个线程在两个核上并行 */
	uint64 t0 = sys_uptime();
	work_sink += work(WORK_N);
	uint64 t1 = sys_uptime();
	tid[0] = thread_create(half_work, 0);
	tid[1] = thread_create(half_work, 0);
	thread_join(tid[0], 0);
	thread_join(tid[1], 0);
	uint64 t2 = sys_uptime();
	fprintf(STDOUT, "       one thread: %d ticks, two threads: %d ticks\n", (int)(t1 - t0), (int)(t2 - t1));
	check(t2 - t1 < t1 - t0, "two threads finish the same work faster than one");

	/* 9. 停止与继续整个进程 */
	child = (int)sys_fork();
	if (child == 0) {
		thread_create(spin_forever, 0);
		thread_create(spin_forever, 0);
		spin_forever(0);
	}
	sys_sleep(2);
	sys_kill(child, SIGSTOP);
	st = 0;
	int r = sys_waitpid(child, &st, WAIT_UNTRACED);
	sys_sleep(3);
	int nthreads = 0, nstopped = 0;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if (info.pid != 0 && info.tgid == child) {
			nthreads++;
			nstopped += info.state == 5;
		}
	check(r == child && WIFSTOPPED(st) && nthreads == 3 && nstopped == 3, "SIGSTOP stops all 3 threads of the process");
	sys_kill(child, SIGCONT);
	sys_sleep(3);
	nstopped = 0;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if (info.pid != 0 && info.tgid == child)
			nstopped += info.state == 5;
	check(nstopped == 0, "SIGCONT continues all of them");
	sys_kill(child, SIGKILL);
	sys_waitpid(child, &st, 0);

	/* 10. 多线程的进程fork、exec */
	child = (int)sys_fork();
	if (child == 0) {
		thread_create(spin_forever, 0);
		thread_create(spin_forever, 0);
		int g = (int)sys_fork();
		if (g == 0) {
			/* fork出的子进程只有调用者这一个线程 */
			int n = 0;
			procinfo_t pi;
			for (uint32 slot = 0; sys_procinfo(slot, &pi) == 0; slot++)
				if (pi.pid != 0 && pi.tgid == (int)sys_getpid())
					n++;
			sys_exit(n);
		}
		uint32 gs = 0;
		sys_waitpid(g, &gs, 0);
		if (gs != 1)
			sys_exit(10 + gs);
		char *args[] = {"echo", "exec from a multithreaded process", 0};
		sys_exec("/bin/echo", args);
		sys_exit(3);
	}
	st = 1;
	sys_waitpid(child, &st, 0);
	check(st == 0 && nproc_used() == before, "fork copies only the calling thread; exec ends the other threads");

	/* 11. close不影响正在使用这个fd的线程: 文件在系统调用期间持有引用 */
	child = (int)sys_fork();
	if (child == 0) {
		sys_pipe(close_fds);
		int t = thread_create(blocked_reader, 0);
		sys_sleep(2); /* 读线程已经阻塞在read里 */
		int rc = (int)sys_close(close_fds[0]);
		uint32 other[4];
		sys_pipe(other); /* 复用刚空出的文件表项 */
		sys_pipe(other + 2);
		int w = (int)sys_write(close_fds[1], 2, "hi");
		sys_close(close_fds[1]); /* 万一读端已经没了, 让读线程读到EOF而不是一直等 */
		int got = -1;
		thread_join(t, &got);
		fprintf(STDOUT, "       close returned %d, write returned %d, the blocked read returned %d\n", rc, w, got);
		sys_exit(rc == 0 && w == 2 && got == 2 && close_buf[0] == 'h' && close_buf[1] == 'i' ? 0 : 1);
	}
	st = 1;
	sys_waitpid(child, &st, 0);
	check(st == 0, "closing an fd another thread is reading from: the read still completes");

	/*
		12. pipe的用户指针是坏的, 回滚时另一个线程正在关闭这两个fd: 不能重复释放
		结束后还能建很多管道, 说明也没有泄漏file
	*/
	child = (int)sys_fork();
	if (child == 0) {
		stop_bg = 0;
		int t = thread_create(close_loop, 0);
		for (int i = 0; i < 100000; i++)
			sys_pipe((uint32 *)0);
		stop_bg = 1;
		thread_join(t, 0);
		sys_exit(0);
	}
	st = 1;
	sys_waitpid(child, &st, 0);
	ok = st == 0;
	for (int i = 0; i < 200 && ok; i++) {
		uint32 p[2];
		ok = sys_pipe(p) == 0 && sys_close(p[0]) == 0 && sys_close(p[1]) == 0;
	}
	check(ok, "failing pipe() racing with close: no double free, no leak");

	/* 13. dup的同时另一个线程关闭新旧两个fd */
	child = (int)sys_fork();
	if (child == 0) {
		stop_bg = 0;
		int t = thread_create(close_loop, 0);
		for (int i = 0; i < 100000; i++) {
			uint32 fd = sys_open("/", OPEN_READ);
			sys_dup(fd);
			sys_close(fd);
		}
		stop_bg = 1;
		thread_join(t, 0);
		sys_exit(0);
	}
	st = 1;
	sys_waitpid(child, &st, 0);
	check(st == 0, "dup() racing with close of both fds: no use after free");

	/*
		14. 另一个线程在mmap/munmap时fork: 子进程的映射记录和页面必须是同一时刻的
		如果记录里没有这一页而页表里还留着它, 子进程重新mmap会读到旧内容
	*/
	child = (int)sys_fork();
	if (child == 0) {
		stop_bg = 0;
		int t = thread_create(map_loop, 0);
		int stale = 0;
		for (int i = 0; i < 300; i++) {
			int g = (int)sys_fork();
			if (g == 0)
				sys_exit(sys_mmap(FORK_VA, PGSIZE) == FORK_VA && *(volatile int *)FORK_VA != 0);
			uint32 gs = 0;
			sys_waitpid(g, &gs, 0);
			stale += gs != 0;
		}
		stop_bg = 1;
		thread_join(t, 0);
		fprintf(STDOUT, "       %d of 300 forks saw a stale page\n", stale);
		sys_exit(stale != 0);
	}
	st = 1;
	sys_waitpid(child, &st, 0);
	check(st == 0, "fork during mmap/munmap in another thread gets a consistent address space");

	if (fails == 0)
		fprintf(STDOUT, "all checks passed\n");
	else
		fprintf(STDOUT, "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
