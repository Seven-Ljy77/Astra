/*
 * 来源: 本项目原创，拓展四的测试。GPL v2。
 */
/*
	测试九 (Astra拓展) 系统信息系统调用与kill
	uname / memstat总量 / statfs / procinfo / uptime / waitpid, 以及kill对不同状态进程的效果:
	死循环的进程(在时钟中断返回用户态前退出)、sleep中的进程、阻塞在管道读上的进程
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 在进程表中找pid, 返回它的procinfo */
static int find_proc(int pid, procinfo_t *out)
{
	for (uint32 slot = 0; sys_procinfo(slot, out) == 0; slot++)
		if (out->pid == pid)
			return 1;
	return 0;
}

/* kill一个子进程并检查它确实被SIGKILL终止 (退出码128+9, 信号机制引入之前是-1) */
static void kill_and_check(int pid, char *what)
{
	uint32 status = 0;
	int ok = sys_kill(pid, SIGKILL) == 0;
	ok = ok && (int)sys_wait(&status) == pid && (int)status == 128 + SIGKILL;
	check(ok, what);
}

void main(int argc, char *argv[])
{
	/* uname */
	utsname_t u;
	check(sys_uname(&u) == 0 && strcmp(u.sysname, "Astra") == 0 && strcmp(u.machine, "riscv64") == 0 && u.ncpu == 2,
		"uname: Astra / riscv64 / 2 CPUs");

	/* memstat总量 */
	memstat_t m;
	sys_memstat(&m);
	check(m.total_kernel_pages > 0 && m.total_user_pages > 0 &&
		m.free_kernel_pages <= m.total_kernel_pages && m.free_user_pages <= m.total_user_pages,
		"memstat: totals are reported and free <= total");

	/* statfs: 写入一个8个块的文件, 空闲块减少8; 删除后恢复 */
	statfs_t s0, s1, s2;
	check(sys_statfs(&s0) == 0 && s0.block_size == 4096 && s0.free_blocks <= s0.total_blocks, "statfs succeeds");
	static char block[4096];
	uint32 fd = sys_open("/df_test", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < 8; i++)
		sys_write(fd, sizeof(block), block);
	sys_close(fd);
	sys_statfs(&s1);
	check(s0.free_blocks - s1.free_blocks == 8 && s0.free_inodes - s1.free_inodes == 1,
		"writing a 32KB file uses 8 blocks and 1 inode");
	sys_unlink("/df_test");
	sys_statfs(&s2);
	check(s2.free_blocks == s0.free_blocks && s2.free_inodes == s0.free_inodes, "unlink returns them");

	/* procinfo */
	procinfo_t me;
	check(find_proc(sys_getpid(), &me) && strcmp(me.name, "test_9") == 0 && me.state == 2 && me.vsz_pages > 0,
		"procinfo finds this process (name test_9, RUNNING)");
	check(sys_procinfo(32, &me) == (uint32)-1, "procinfo with slot out of range fails");

	/* uptime */
	uint64 t0 = sys_uptime();
	sys_sleep(5);
	uint64 t1 = sys_uptime();
	check(t1 - t0 >= 5 && t1 - t0 <= 7, "uptime advances by about 5 ticks across sleep(5)");

	/* kill */
	check(sys_kill(99999, SIGKILL) == -1, "kill of a non-existent pid fails");
	check(sys_kill(1, SIGKILL) == -1, "the first process (pid 1) cannot be killed");

	int pid = sys_fork();
	if (pid == 0)
		for (;;)
			;               // 死循环
	sys_sleep(2);
	procinfo_t c;
	check(find_proc(pid, &c) && c.ppid == (int)sys_getpid(), "child appears in procinfo with the right parent");
	kill_and_check(pid, "kill a process spinning in user mode");

	pid = sys_fork();
	if (pid == 0) {
		sys_sleep(100000);  // 长时间睡眠
		sys_exit(0);
	}
	sys_sleep(2);
	check(find_proc(pid, &c) && c.state == 3, "sleeping child is shown as SLEEPING");
	kill_and_check(pid, "kill a process sleeping in sleep()");

	uint32 fds[2];
	sys_pipe(fds);
	pid = sys_fork();
	if (pid == 0) {
		char ch;
		sys_close(fds[1]);
		sys_read(fds[0], 1, &ch); // 父进程不写也不关闭写端: 永远阻塞
		sys_exit(0);
	}
	sys_sleep(2);
	kill_and_check(pid, "kill a process blocked on a pipe read");
	sys_close(fds[0]);
	sys_close(fds[1]);

	check(!find_proc(pid, &c), "killed child is gone after wait");

	/* waitpid: 不阻塞的等待, 以及只等待指定的子进程 */
	int slow = sys_fork();
	if (slow == 0) {
		sys_sleep(20);
		sys_exit(7);
	}
	int fast = sys_fork();
	if (fast == 0)
		sys_exit(3);
	uint32 st = 0;
	check(sys_waitpid(slow, &st, WAIT_NOHANG) == 0, "waitpid(WAIT_NOHANG) returns 0 while the child is running");
	check(sys_waitpid(slow, &st, 0) == slow && st == 7, "waitpid(slow) waits for that child, even though another exited first");
	check(sys_waitpid(-1, &st, 0) == fast && st == 3, "the other child is still there for waitpid(-1)");
	check(sys_waitpid(-1, &st, WAIT_NOHANG) == -1, "waitpid with no children left returns -1");

	/*
		孤儿进程: 子进程A fork出孙进程G后立即退出, G被1号进程收养;
		G退出后应当由1号进程回收, 不能一直停在ZOMBIE状态。
		做两轮: 原来的1号进程只wait一次, 第一个孤儿恰好会被那次wait回收, 第二个才会留下僵尸
	*/
	for (int round = 1; round <= 2; round++) {
		uint32 pp[2];
		sys_pipe(pp);
		int a = sys_fork();
		if (a == 0) {
			int g = sys_fork();
			if (g == 0) {
				sys_sleep(5);
				sys_exit(0);
			}
			sys_write(pp[1], sizeof(g), &g);
			sys_exit(0);
		}
		int g = 0;
		sys_read(pp[0], sizeof(g), &g);
		sys_close(pp[0]);
		sys_close(pp[1]);
		int ok = sys_waitpid(a, &st, 0) == a;
		ok = ok && find_proc(g, &c) && c.ppid == 1;
		sys_sleep(10);
		ok = ok && !find_proc(g, &c);
		check(ok, round == 1 ? "orphan #1 is adopted by pid 1 and reaped after it exits"
				     : "orphan #2 is adopted by pid 1 and reaped after it exits");
	}

	/* 1号进程在wait中睡眠, 不应空转占用CPU */
	procinfo_t i0, i1;
	find_proc(1, &i0);
	sys_sleep(10);
	find_proc(1, &i1);
	check(i1.state == 3 && i1.cpu_ticks - i0.cpu_ticks <= 1, "pid 1 sleeps in wait instead of spinning");

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
