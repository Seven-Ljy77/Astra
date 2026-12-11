/*
 * 来源: 本项目原创，拓展七的测试。GPL v2。
 */
/*
	测试十一 (Astra拓展) 信号与进程组
	处理函数的调用与返回 (寄存器现场在异步打断后保持不变)、忽略、默认动作与退出码 128+sig、
	SIGKILL不可捕获、处理期间屏蔽同一信号、打断sleep/管道读、进程组信号、fork继承与exec重置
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

void main(int argc, char *argv[])
{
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

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
