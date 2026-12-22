/*
 * 来源: 本项目原创，拓展十一的测试。GPL v2。
 */
/*
	测试十七 (Astra拓展十一) 作业控制
	停止信号与SIGCONT、waitpid(WAIT_UNTRACED)、被停止打断的系统调用在继续后重新执行、
	SIGKILL叫醒被停止的进程、停止信号可以被捕获(SIGSTOP除外)、孤儿进程收到SIGHUP、后台进程读控制台收到SIGTTIN
	(Ctrl-Z、fg、bg等shell功能需要键盘, 见docs/extensions/11-job-control.md中的手工验证)
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static int find_proc(int pid, procinfo_t *out)
{
	for (uint32 slot = 0; sys_procinfo(slot, out) == 0; slot++)
		if (out->pid == pid)
			return 1;
	return 0;
}

static int proc_state(int pid)
{
	procinfo_t info;
	return find_proc(pid, &info) ? info.state : -1;
}

/* 等待子进程被停止, 返回让它停止的信号; 子进程退出或出错返回-1 */
static int wait_stopped(int pid)
{
	uint32 st = 0;
	if (sys_waitpid(pid, &st, WAIT_UNTRACED) != pid || !WIFSTOPPED(st))
		return -1;
	return WSTOPSIG(st);
}

static int wait_exit(int pid)
{
	uint32 st = 0;
	if (sys_waitpid(pid, &st, 0) != pid)
		return -1000;
	return (int)st;
}

static void spin_forever(void)
{
	volatile int x = 0;
	while (1)
		x++;
}

static volatile int got_tstp;
static void on_tstp(int sig)
{
	got_tstp = sig;
}

void main(int argc, char *argv[])
{
	/* 1. SIGSTOP和SIGKILL一样不能捕获或忽略 */
	check(signal(SIGSTOP, SIG_IGN) == SIG_ERR && signal(SIGSTOP, on_tstp) == SIG_ERR,
		"SIGSTOP cannot be caught or ignored");

	/* 2. 停止一个死循环的进程: waitpid报告一次, 状态为T, 不再占用CPU; SIGCONT后继续 */
	int pid = (int)sys_fork();
	if (pid == 0)
		spin_forever();
	sys_sleep(2);
	check(sys_kill(pid, SIGSTOP) == 0 && wait_stopped(pid) == SIGSTOP, "waitpid(WAIT_UNTRACED) reports SIGSTOP");
	procinfo_t a, b;
	find_proc(pid, &a);
	sys_sleep(5);
	find_proc(pid, &b);
	check(a.state == 5 && b.state == 5 && b.cpu_ticks == a.cpu_ticks, "stopped process is in state T and uses no CPU");
	uint32 st = 0;
	check(sys_waitpid(pid, &st, WAIT_NOHANG | WAIT_UNTRACED) == 0, "a stop is reported only once");
	sys_kill(pid, SIGCONT);
	sys_sleep(5);
	find_proc(pid, &b);
	check(b.state != 5 && b.cpu_ticks > a.cpu_ticks, "SIGCONT makes it run again");
	sys_kill(pid, SIGKILL);
	check(wait_exit(pid) == 128 + SIGKILL, "running child is killed afterwards");

	/* 3. SIGKILL叫醒被停止的进程, 让它退出 */
	pid = (int)sys_fork();
	if (pid == 0)
		spin_forever();
	sys_kill(pid, SIGTSTP);
	check(wait_stopped(pid) == SIGTSTP, "SIGTSTP stops a process by default");
	sys_kill(pid, SIGKILL);
	check(wait_exit(pid) == 128 + SIGKILL, "SIGKILL ends a stopped process");

	/* 4. 管道读被停止打断: 停止期间写入数据, 继续后重新读, 读到数据而不是0个字节 */
	uint32 fds[2];
	sys_pipe(fds);
	pid = (int)sys_fork();
	if (pid == 0) {
		sys_close(fds[1]);
		char c = 0;
		uint32 n = sys_read(fds[0], 1, &c);
		sys_exit(n == 1 ? (uint32)c : 200 + n);
	}
	sys_close(fds[0]);
	sys_sleep(3);
	check(proc_state(pid) == 3, "child blocks in pipe read");
	sys_kill(pid, SIGTSTP);
	check(wait_stopped(pid) == SIGTSTP, "blocked reader is stopped");
	sys_write(fds[1], 1, "x");
	sys_sleep(2);
	check(proc_state(pid) == 5, "it stays stopped although data arrived");
	sys_kill(pid, SIGCONT);
	check(wait_exit(pid) == 'x', "after SIGCONT the read restarts and gets the data");
	sys_close(fds[1]);

	/* 5. sleep被停止打断: 继续后重新睡, 不会提前返回 */
	pid = (int)sys_fork();
	if (pid == 0) {
		uint64 t0 = sys_uptime();
		sys_sleep(20);
		sys_exit(sys_uptime() - t0 >= 20 ? 1 : 0);
	}
	sys_sleep(3);
	sys_kill(pid, SIGSTOP);
	wait_stopped(pid);
	sys_sleep(3);
	sys_kill(pid, SIGCONT);
	check(wait_exit(pid) == 1, "an interrupted sleep restarts after SIGCONT");

	/* 6. SIGTSTP可以被捕获: 运行处理函数, 不停止; 默认动作的SIGCONT对运行中的进程没有影响 */
	sys_pipe(fds);
	pid = (int)sys_fork();
	if (pid == 0) {
		signal(SIGTSTP, on_tstp);
		sys_write(fds[1], 1, "r"); /* 处理函数已经装好 */
		while (!got_tstp)
			;
		sys_exit(got_tstp);
	}
	char c;
	sys_read(fds[0], 1, &c);
	sys_kill(pid, SIGCONT);
	sys_kill(pid, SIGTSTP);
	st = 0;
	int r = sys_waitpid(pid, &st, WAIT_UNTRACED);
	check(r == pid && !WIFSTOPPED(st) && (int)st == SIGTSTP, "a SIGTSTP handler runs instead of stopping");
	sys_close(fds[0]);
	sys_close(fds[1]);

	/* 7. 孤儿进程: 父进程退出时被停止的子进程收到SIGHUP+SIGCONT而结束, 不会永远停着 */
	sys_pipe(fds);
	pid = (int)sys_fork();
	if (pid == 0) {
		int g = (int)sys_fork();
		if (g == 0) {
			sys_kill((int)sys_getpid(), SIGSTOP);
			spin_forever(); /* 继续之后不会主动结束, 只能靠SIGHUP */
		}
		wait_stopped(g);
		sys_write(fds[1], sizeof(g), &g);
		sys_exit(0);
	}
	int g = 0;
	sys_read(fds[0], sizeof(g), &g);
	wait_exit(pid);
	int gone = 0;
	for (int i = 0; i < 20 && !gone; i++) {
		int s = proc_state(g);
		gone = s == -1 || s == 4;
		if (!gone)
			sys_sleep(1);
	}
	check(g > 0 && gone, "stopped orphan gets SIGHUP and SIGCONT and exits");
	sys_close(fds[0]);
	sys_close(fds[1]);

	/* 8. 不在前台进程组的进程读控制台: 收到SIGTTIN而停止 */
	sys_setpgid(0, 0);
	sys_tcsetpgrp((int)sys_getpid());
	pid = (int)sys_fork();
	if (pid == 0) {
		sys_setpgid(0, 0);
		char ch;
		sys_read(STDIN, 1, &ch);
		sys_exit(0);
	}
	check(wait_stopped(pid) == SIGTTIN, "background reader of the console is stopped by SIGTTIN");
	sys_kill(pid, SIGKILL);
	wait_exit(pid);
	sys_tcsetpgrp(0);

	if (fails == 0)
		fprintf(STDOUT, "all checks passed\n");
	else
		fprintf(STDOUT, "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
