/*
 * 来源: 本项目原创，拓展七的测试。GPL v2。
 */
/*
	测试十一 (Astra拓展) 信号与进程组
	处理函数的调用与返回 (寄存器现场在异步打断后保持不变)、忽略、默认动作与退出码 128+sig、
	SIGKILL不可捕获、处理期间屏蔽同一信号、打断sleep/管道读、进程组信号、fork继承与exec重置
	浮点现场: 进程切换、信号处理函数、fork、exec
	信号与睡眠的竞争: 在进程正要睡下的时刻发SIGKILL, 它必须总能退出
	Ctrl-C (控制台 -> 前台进程组) 需要键盘, 用按键脚本在shell里测试, 见文档
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static volatile int hits = 0, last_sig = 0, depth = 0, max_depth = 0;

static void on_signal(int sig)
{
	hits++;
	last_sig = sig;
}

/* 处理函数里再给自己发同一个信号: 它应该被屏蔽, 等这次处理函数返回后才投递 */
static void on_nested(int sig)
{
	depth++;
	if (depth > max_depth)
		max_depth = depth;
	hits++;
	if (hits == 1)
		sys_kill(sys_getpid(), sig);
	depth--;
}

/* 处理函数故意大量使用寄存器, 用来检验被打断的代码的寄存器现场能够完整恢复 */
static volatile uint64 sink;
static void on_scramble(int sig)
{
	uint64 a = sig, b = 3, c = 5, d = 7, e = 11, f = 13, g = 17, h = 19;
	for (int i = 0; i < 100; i++) {
		a = a * 31 + b; b ^= c << 1; c += d * e; d = e ^ f; e += g; f = g * h; g ^= a; h += b;
	}
	sink = a + b + c + d + e + f + g + h;
	hits++;
}

/* 一段只依赖寄存器的计算: 有无信号打断, 结果都必须相同 */
static uint64 compute(uint32 n)
{
	uint64 x = 1, y = 2, z = 3, w = 4, u = 5, v = 6;
	for (uint32 i = 0; i < n; i++) {
		x = x * 6364136223846793005ul + y;
		y ^= x >> 7;
		z += y * 3 + w;
		w ^= z << 3;
		u = u * 31 + (w >> 11);
		v += u ^ x;
	}
	return x ^ y ^ z ^ w ^ u ^ v;
}

/*
	等待子进程pid退出, 返回退出码
	waitpid可能被发给自己的信号打断而返回-1 (类似Linux的EINTR), 此时重新等待
*/
static int child_status(int pid)
{
	uint32 st = 0;
	for (int tries = 0; tries < 100; tries++)
		if (sys_waitpid(pid, &st, 0) == pid)
			return (int)st;
	return -999;
}

/*
	浮点现场 (f0~f31和fcsr)
	fp_hold: 把32个浮点寄存器和fcsr设成由seed决定的值, 只用整数指令空转us微秒, 再全部读出来比较
	整个过程在一段汇编里, 编译器不会插入别的浮点指令
*/
#define FP_ALL(op) \
	op " f0,0(%1)\n" op " f1,8(%1)\n" op " f2,16(%1)\n" op " f3,24(%1)\n" \
	op " f4,32(%1)\n" op " f5,40(%1)\n" op " f6,48(%1)\n" op " f7,56(%1)\n" \
	op " f8,64(%1)\n" op " f9,72(%1)\n" op " f10,80(%1)\n" op " f11,88(%1)\n" \
	op " f12,96(%1)\n" op " f13,104(%1)\n" op " f14,112(%1)\n" op " f15,120(%1)\n" \
	op " f16,128(%1)\n" op " f17,136(%1)\n" op " f18,144(%1)\n" op " f19,152(%1)\n" \
	op " f20,160(%1)\n" op " f21,168(%1)\n" op " f22,176(%1)\n" op " f23,184(%1)\n" \
	op " f24,192(%1)\n" op " f25,200(%1)\n" op " f26,208(%1)\n" op " f27,216(%1)\n" \
	op " f28,224(%1)\n" op " f29,232(%1)\n" op " f30,240(%1)\n" op " f31,248(%1)\n"
#define FP_CLOBBER \
	"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7", "fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5", \
	"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7", "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"

static bool fp_hold(uint64 seed, uint64 us)
{
	uint64 v[32], fcsr = (seed % 4) << 5 | (seed % 32), end = rdtime() + us * 10, now;
	for (int i = 0; i < 32; i++)
		v[i] = seed * 1000 + i;
	uint64 want = fcsr, *pv = v;
	asm volatile(FP_ALL("fld")
	             "fscsr %2\n"
	             "1: rdtime %0\n"
	             "bltu %0, %3, 1b\n"
	             "frcsr %2\n"
	             : "=&r"(now), "+r"(pv), "+r"(fcsr) : "r"(end) : "memory", FP_CLOBBER);
	uint64 out[32];
	uint64 *po = out;
	/* 两段汇编之间编译器不使用浮点寄存器 (整个程序没有浮点运算) */
	asm volatile(FP_ALL("fsd") : "=&r"(now), "+r"(po) : : "memory");
	for (int i = 0; i < 32; i++)
		if (out[i] != seed * 1000 + i)
			return false;
	return fcsr == want;
}

/* 处理函数改写全部浮点寄存器 */
static void on_fp_scramble(int sig)
{
	fp_hold(77, 0);
	hits++;
}

static void fp_tests(void)
{
	/* 4个进程(多于核数)各自占用浮点寄存器, 互相切换 */
	int pid[4], bad = 0;
	for (int i = 0; i < 4; i++)
		if ((pid[i] = sys_fork()) == 0)
			sys_exit(fp_hold(i + 1, 1500000) ? 0 : 1);
	for (int i = 0; i < 4; i++)
		bad += child_status(pid[i]) != 0;
	fprintf(STDOUT, "       %d of 4 processes saw their FP registers change\n", bad);
	check(bad == 0, "FP registers and fcsr are private to each process");

	/* 处理函数用过浮点之后, 被打断的代码的浮点寄存器不变 */
	signal(SIGUSR1, on_fp_scramble);
	hits = 0;
	int me = sys_getpid();
	int p = sys_fork();
	if (p == 0) {
		for (int i = 0; i < 5; i++) {
			sys_sleep(1);
			sys_kill(me, SIGUSR1);
		}
		sys_exit(0);
	}
	bool ok = fp_hold(9, 1500000);
	child_status(p);
	check(hits >= 3 && ok, "FP registers survive signal handlers that use them");
	signal(SIGUSR1, SIG_DFL);

	/* fork的子进程得到父进程的浮点寄存器; exec之后是0, 看不到原来程序留下的值 */
	uint64 x = 12345;
	asm volatile("fmv.d.x fs3, %0" : : "r"(x) : "fs3");
	p = sys_fork();
	if (p == 0) {
		asm volatile("fmv.x.d %0, fs3" : "=r"(x));
		sys_exit(x == 12345 ? 0 : 1);
	}
	check(child_status(p) == 0, "fork copies the FP registers");
	p = sys_fork();
	if (p == 0) {
		char *args[] = {"test_11", "fpzero", NULL};
		asm volatile("fmv.d.x fs3, %0" : : "r"(x) : "fs3");
		sys_exec("/test/test_11", args);
		sys_exit(99);
	}
	check(child_status(p) == 0, "exec starts with cleared FP registers");
}

/*
	信号与睡眠的竞争: 子进程通知父进程之后马上去睡眠, 父进程同时发SIGKILL (间隔每次不同)
	等待的代码先检查信号、再睡下, 如果信号恰好落在两步之间而没有被发现, 子进程就永远睡下去
	kind 0: 阻塞在管道读上; 1: 阻塞在futex上; 2: 一个非主线程在join另一个线程时, 主线程exit
	返回没有在2秒内退出的次数
*/
static uint32 race_go[2], race_block[2];
static int race_word;

static int race_reader(void *arg)
{
	char c;
	sys_read(race_block[0], 1, &c);
	return 0;
}

static int race_joiner(void *arg)
{
	sys_write(race_go[1], 1, "x");
	thread_join(*(int *)arg, NULL);
	return 0;
}

static int kill_race(int kind, int rounds)
{
	int lost = 0;
	char c;
	for (int i = 0; i < rounds && lost == 0; i++) {
		sys_pipe(race_go);
		sys_pipe(race_block);
		int pid = sys_fork();
		if (pid == 0) {
			if (kind == 2) {
				int t = thread_create(race_reader, NULL);
				thread_create(race_joiner, &t);
				sys_read(race_go[0], 1, &c);
				for (volatile int d = 0; d < (i * 7) % 600; d++)
					;
				sys_exit(0);
			}
			sys_write(race_go[1], 1, "x");
			if (kind == 0)
				sys_read(race_block[0], 1, &c);
			else
				sys_futex(&race_word, FUTEX_WAIT, 0);
			sys_exit(0);
		}
		if (kind != 2) {
			sys_read(race_go[0], 1, &c);
			for (volatile int d = 0; d < (i * 7) % 600; d++)
				;
			sys_kill(pid, SIGKILL);
		}
		uint64 t0 = rdtime();
		uint32 st;
		while (sys_waitpid(pid, &st, WAIT_NOHANG) == 0) {
			if (rdtime() - t0 > 20000000) {
				fprintf(STDOUT, "       round %d: still asleep 2 s after SIGKILL\n", i);
				lost++;
				sys_kill(pid, SIGKILL); /* 再发一次会叫醒它 */
				child_status(pid);
				break;
			}
		}
		for (int j = 0; j < 2; j++) {
			sys_close(race_go[j]);
			sys_close(race_block[j]);
		}
	}
	return lost;
}

void main(int argc, char *argv[])
{
	if (argc == 2 && argv[1][0] == 'f') { /* fp_tests中exec的自己: 浮点寄存器应该是0 */
		uint64 x;
		asm volatile("fmv.x.d %0, fs3" : "=r"(x));
		sys_exit(x == 0 ? 0 : 1);
	}

	/* 1. 处理函数被调用, 参数是信号号, 返回后继续执行 */
	hits = 0;
	check(signal(SIGUSR1, on_signal) == SIG_DFL, "signal() returns the previous disposition (SIG_DFL)");
	sys_kill(sys_getpid(), SIGUSR1);
	check(hits == 1 && last_sig == SIGUSR1, "handler runs once with the signal number, then execution continues");

	/* 2. 异步打断: 子进程不停地给父进程发信号, 父进程的计算结果必须和没有信号时相同 */
	uint32 n = 3000000;
	uint64 expect = compute(n);
	signal(SIGUSR1, on_scramble);
	hits = 0;
	int me = sys_getpid();
	int pid = sys_fork();
	if (pid == 0) {
		for (int i = 0; i < 20; i++) {
			sys_sleep(1);
			sys_kill(me, SIGUSR1);
		}
		sys_exit(0);
	}
	uint64 got = expect, t0 = sys_uptime();
	while (hits < 5 && sys_uptime() - t0 < 100) { /* 计算期间至少被打断5次 */
		got = compute(n);
		if (got != expect)
			break;
	}
	child_status(pid);
	check(hits >= 5 && got == expect, "registers survive asynchronous signals (same result with and without interruption)");

	/* 3. 忽略 */
	check(signal(SIGUSR2, SIG_IGN) == SIG_DFL, "set SIGUSR2 to SIG_IGN");
	check(sys_kill(sys_getpid(), SIGUSR2) == 0, "an ignored signal can be sent and the process keeps running");
	signal(SIGUSR2, SIG_DFL);

	/* 4. 默认动作: 终止, 退出码128+sig */
	pid = sys_fork();
	if (pid == 0) {
		while (1)
			;
	}
	sys_sleep(1);
	sys_kill(pid, SIGINT);
	check(child_status(pid) == 128 + SIGINT, "default SIGINT terminates a spinning child with status 130");

	/* 5. SIGKILL不能被捕获或忽略 */
	check(signal(SIGKILL, on_signal) == SIG_ERR && signal(SIGKILL, SIG_IGN) == SIG_ERR, "SIGKILL cannot be caught or ignored");
	check(signal(99, on_signal) == SIG_ERR && sys_kill(sys_getpid(), 99) == -1, "invalid signal numbers are rejected");
	pid = sys_fork();
	if (pid == 0) {
		signal(SIGINT, SIG_IGN);
		signal(SIGTERM, SIG_IGN);
		while (1)
			;
	}
	sys_sleep(1);
	sys_kill(pid, SIGINT);
	sys_kill(pid, SIGTERM);
	sys_sleep(1);
	check(sys_kill(pid, 0) == 0, "child ignoring SIGINT/SIGTERM is still alive");
	sys_kill(pid, SIGKILL);
	check(child_status(pid) == 128 + SIGKILL, "SIGKILL still terminates it (status 137)");

	/* 6. 处理期间屏蔽同一信号 */
	hits = depth = max_depth = 0;
	signal(SIGUSR1, on_nested);
	sys_kill(sys_getpid(), SIGUSR1);
	check(hits == 2 && max_depth == 1, "the same signal is blocked inside its handler and delivered after it returns");

	/* 7. 打断sleep: 子进程在sleep(100)中收到信号, 处理函数运行, sleep提前返回 */
	uint32 fds[2];
	sys_pipe(fds);
	pid = sys_fork();
	if (pid == 0) {
		hits = 0;
		signal(SIGUSR1, on_signal);
		sys_write(fds[1], 1, "x"); /* 告诉父进程处理函数已经设置好 */
		uint64 t0 = sys_uptime();
		sys_sleep(100);
		sys_exit(hits == 1 && sys_uptime() - t0 < 50 ? 0 : 1);
	}
	char c;
	sys_read(fds[0], 1, &c);
	sys_sleep(2);
	sys_kill(pid, SIGUSR1);
	check(child_status(pid) == 0, "a signal interrupts sleep(), the handler runs and sleep returns early");
	sys_close(fds[0]);
	sys_close(fds[1]);

	/* 8. 打断阻塞的管道读 */
	uint32 p2[2];
	sys_pipe(p2);
	sys_pipe(fds);
	pid = sys_fork();
	if (pid == 0) {
		hits = 0;
		signal(SIGUSR1, on_signal);
		sys_write(fds[1], 1, "x");
		char buf[8];
		uint32 r = sys_read(p2[0], sizeof(buf), buf); /* 管道是空的, 写端也还开着: 会一直阻塞 */
		sys_exit(hits == 1 && r == 0 ? 0 : 1);
	}
	sys_read(fds[0], 1, &c);
	sys_sleep(2);
	sys_kill(pid, SIGUSR1);
	check(child_status(pid) == 0, "a signal interrupts a blocked pipe read (returns 0 after the handler)");
	sys_close(p2[0]); sys_close(p2[1]); sys_close(fds[0]); sys_close(fds[1]);

	/* 9. 进程组: 两个子进程放进同一个新组, kill(-pgid)同时终止它们, 父进程不受影响 */
	int a = sys_fork();
	if (a == 0) {
		sys_setpgid(0, 0);
		while (1)
			sys_sleep(10);
	}
	sys_setpgid(a, a);
	int b = sys_fork();
	if (b == 0) {
		sys_setpgid(0, a);
		while (1)
			sys_sleep(10);
	}
	sys_setpgid(b, a);
	procinfo_t info;
	int in_group = 0;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if ((info.pid == a || info.pid == b) && info.pgid == a)
			in_group++;
	check(in_group == 2, "setpgid puts both children into group a (procinfo shows the pgid)");
	check(sys_kill(-a, SIGTERM) == 0, "kill(-pgid, SIGTERM) succeeds");
	int sa = child_status(a), sb = child_status(b);
	check(sa == 128 + SIGTERM && sb == 128 + SIGTERM, "every process in the group is terminated (status 143)");
	check(sys_setpgid(1, 1) == -1, "setpgid on a process that is not a child fails");

	/* 10. fork继承处理函数; exec把处理函数恢复为默认, 忽略保持忽略 */
	signal(SIGUSR1, on_signal);
	sys_pipe(fds);
	pid = sys_fork();
	if (pid == 0) {
		hits = 0; /* 子进程不调用signal(), 处理函数是从父进程继承的 */
		sys_write(fds[1], 1, "x");
		sys_sleep(100);
		sys_exit(hits == 1 ? 0 : 1);
	}
	sys_read(fds[0], 1, &c);
	sys_sleep(1);
	sys_kill(pid, SIGUSR1);
	check(child_status(pid) == 0, "a forked child runs the handler it inherited");
	sys_close(fds[0]);
	sys_close(fds[1]);

	pid = sys_fork();
	if (pid == 0) {
		signal(SIGUSR1, on_signal); /* exec之后不存在了 -> 默认动作 */
		signal(SIGUSR2, SIG_IGN);   /* exec之后仍然忽略 */
		char *args[] = {"sleep", "20", NULL};
		sys_exec("/bin/sleep", args);
		sys_exit(99);
	}
	sys_sleep(5);
	sys_kill(pid, SIGUSR2);
	sys_sleep(1);
	check(sys_kill(pid, 0) == 0, "after exec, SIG_IGN is kept (SIGUSR2 ignored)");
	sys_kill(pid, SIGUSR1);
	check(child_status(pid) == 128 + SIGUSR1, "after exec, a caught signal is reset to default (status 138)");

	/* 11. 浮点现场 */
	fp_tests();

	/* 12. 信号不能落在"检查信号"与"睡下"之间而丢失 */
	check(kill_race(0, 4000) == 0, "SIGKILL always ends a process about to block on a pipe");
	check(kill_race(1, 4000) == 0, "SIGKILL always ends a process about to block on a futex");
	check(kill_race(2, 1000) == 0, "exit always ends a thread about to block in thread_join");

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
