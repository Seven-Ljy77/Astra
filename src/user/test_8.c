/*
 * 来源: 本项目原创，拓展三的测试。GPL v2。
 */
/*
	测试八 (Astra拓展) 多级反馈队列(MLFQ)调度器
	A. 功能检查: nice / schedstat; 占用CPU的进程被降级, 睡眠的进程保持高优先级; 子进程继承基础优先级
	B. 对照实验: 4个占满CPU的进程 + 1个不断睡眠/醒来的"交互"进程同时运行, 测量交互进程的唤醒延迟
	   (make run PROG=test_8 与 make run PROG=test_8 SCHED=rr 的结果对照, 切换前先make clean)
	C. 时间片不能靠睡眠刷新: 每次快用完时间片就睡1个滴答的进程同样会被降级, 不能比老实计算的进程多占CPU
*/
#include "help.h"

#define TICK_US 100000          // 1个时钟滴答 = 1e6个cycle = 0.1s (rdtime频率10MHz)
#define NHOG 4

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static uint64 now_us(void)
{
	return rdtime() / 10;
}

/* 占用CPU指定的微秒数 */
static void burn(uint64 us)
{
	uint64 end = now_us() + us;
	while (now_us() < end)
		;
}

static schedstat_t self_stat(void)
{
	schedstat_t st;
	sys_schedstat(0, &st);
	return st;
}

void main(int argc, char *argv[])
{
	schedstat_t st;
	uint32 status;

	fprintf(STDOUT, "scheduler: %s\n",
#ifdef SCHED_RR
		"round-robin (baseline)"
#else
		"MLFQ"
#endif
	);

	/* A. 功能 */
	check(sys_nice(4) == (uint32)-1, "nice(4) is out of range");
	check(sys_schedstat(9999, &st) == (uint32)-1, "schedstat of a non-existent pid fails");
	st = self_stat();
	check(st.pid == (int)sys_getpid() && st.prio == 0 && st.base_prio == 0, "a new process starts at level 0");

	check(sys_nice(2) == 0, "nice(2) succeeds");
	st = self_stat();
	check(st.base_prio == 2 && st.prio == 2, "nice moves the process to level 2 immediately");
	if (sys_fork() == 0) {
		schedstat_t cs = self_stat();
		sys_exit(cs.base_prio == 2 ? 0 : 1);
	}
	sys_wait(&status);
	check(status == 0, "a child inherits the parent's base priority");
	sys_nice(0);

	/* 占用CPU超过 1+2+4=7 个滴答的进程应该被降到最低级 */
	if (sys_fork() == 0) {
		burn(9 * TICK_US);
		schedstat_t cs = self_stat();
		fprintf(STDOUT, "cpu hog after 0.9s of work: level %d, %d ticks of CPU, scheduled %d times\n",
			cs.prio, (int)cs.cpu_ticks, (int)cs.nsched);
#ifdef SCHED_RR
		sys_exit(cs.cpu_ticks >= 4 ? 0 : 1);
#else
		sys_exit(cs.prio == 3 ? 0 : 1);
#endif
	}
	sys_wait(&status);
#ifdef SCHED_RR
	check(status == 0, "(baseline) CPU time is accounted, there is no demotion");
#else
	check(status == 0, "a process that keeps burning CPU is demoted to the lowest level");
#endif

	/* 不断睡眠的进程保持在最高级 */
	if (sys_fork() == 0) {
		for (int i = 0; i < 8; i++) {
			burn(5000);
			sys_sleep(1);
		}
		schedstat_t cs = self_stat();
		fprintf(STDOUT, "sleeper after 8 sleeps: level %d, %d ticks of CPU\n", cs.prio, (int)cs.cpu_ticks);
		sys_exit(cs.prio == 0 ? 0 : 1);
	}
	sys_wait(&status);
	check(status == 0, "a process that mostly sleeps stays at level 0");

	/* B. 对照实验 */
	uint32 fds[2];
	sys_pipe(fds);
	for (int i = 0; i < NHOG; i++) {
		if (sys_fork() == 0) {
			burn(5000000);               // 5秒
			schedstat_t cs = self_stat();
			uint32 ticks = (uint32)cs.cpu_ticks;
			sys_write(fds[1], 4, &ticks);
			sys_exit(0);
		}
	}

	/*
		先等2个滴答, 让新建的CPU密集进程用完0级的时间片、降到低级队列再开始测量:
		新进程从0级开始, 有完整的0级时间片 (按实际运行时间扣除), 这期间它们与交互进程同级, 不会被抢占。
		这里要测的是交互进程与"已经被识别为CPU密集"的进程竞争时的响应
	*/
	sys_sleep(2);

	uint64 worst = 0, total = 0;
	int rounds = 20;
	for (int i = 0; i < rounds; i++) {
		uint64 t0 = now_us();
		sys_sleep(1);
		uint64 elapsed = now_us() - t0;
		// sleep(1)理想情况下在下一个滴答边界醒来, 耗时0~0.1s (平均约0.05s); 更长的部分是被唤醒后等待CPU的时间
		total += elapsed;
		if (elapsed > worst)
			worst = elapsed;
	}
	schedstat_t me = self_stat();
	fprintf(STDOUT, "interactive process (%d sleep/wake rounds) competing with %d CPU hogs:\n", rounds, NHOG);
	fprintf(STDOUT, "  sleep(1) takes: average %d ms, worst %d ms (ideal: <= 100 ms) (level %d, %d ticks of CPU)\n",
		(int)(total / rounds / 1000), (int)(worst / 1000), me.prio, (int)me.cpu_ticks);

	sys_close(fds[1]);
	uint32 ticks, sum = 0;
	fprintf(STDOUT, "  CPU ticks used by each hog:");
	for (int i = 0; i < NHOG; i++) {
		if (sys_read(fds[0], 4, &ticks) != 4)
			break;
		sum += ticks;
		fprintf(STDOUT, " %d", ticks);
	}
	fprintf(STDOUT, " (total %d)\n", sum);
	for (int i = 0; i < NHOG; i++)
		sys_wait(&status);

#ifndef SCHED_RR
	check(worst < 2 * TICK_US, "MLFQ: sleep(1) of the interactive process never takes more than 2 ticks");
#endif
	/* C. 每次只用0.8个滴答就睡眠的进程: 用掉的时间要累计, 不能因为睡眠而重新得到完整的时间片 */
	sys_close(fds[0]);
	sys_pipe(fds);
	if (sys_fork() == 0) {
		int lowest = 0;
		/* 5轮就应该降到2级; 期间最多遇到一次周期提升, 所以运行12轮, 取到过的最低级别 */
		for (int i = 0; i < 12; i++) {
			burn(80000);
			sys_sleep(1);
			schedstat_t cs = self_stat();
			if (cs.prio > lowest)
				lowest = cs.prio;
		}
		fprintf(STDOUT, "process that sleeps just before its slice ends: lowest level reached %d\n", lowest);
		sys_exit(lowest >= 2 ? 0 : 1);
	}
	sys_wait(&status);
#ifndef SCHED_RR
	check(status == 0, "sleeping just before the slice ends does not avoid demotion");
#endif

	int pids[4];
	for (int i = 0; i < 4; i++) {
		if ((pids[i] = sys_fork()) == 0) {
			while (1) {
				burn(80000);
				if (i >= 2)
					sys_sleep(1);
			}
		}
	}
	sys_sleep(100);
	int cpu[4];
	for (int i = 0; i < 4; i++) {
		sys_schedstat(pids[i], &st);
		cpu[i] = (int)st.cpu_ticks;
	}
	for (int i = 0; i < 4; i++)
		sys_kill(pids[i], SIGKILL);
	for (int i = 0; i < 4; i++)
		sys_wait(&status);
	fprintf(STDOUT, "CPU ticks in 10 s: always computing %d %d, sleeping before the slice ends %d %d\n",
		cpu[0], cpu[1], cpu[2], cpu[3]);
#ifndef SCHED_RR
	check(cpu[2] + cpu[3] <= cpu[0] + cpu[1], "they get no more CPU than processes that compute all the time");
#endif

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
