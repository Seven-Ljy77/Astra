/*
 * 来源: 本项目原创。GPL v2。
 */
/*
 * panic N: 让内核panic, 检查停机与调用栈 (内核需要用 PANIC_TEST=1 构建, 由 scripts/panictest.sh 使用)
 *   N的含义见 src/kernel/lib/panic.c 的 panic_test
 * 同时让另一个进程在另一个核上不停输出, 用来确认panic之后它停下了
 */
#include "help.h"

void main(int argc, char *argv[])
{
	if (argc != 2) {
		fprintf(STDERR, "usage: panic 1|2|3|4\n");
		sys_exit(1);
	}
	uint32 n = argv[1][0] - '0';

	int pid = sys_fork();
	if (pid == 0) {
		if (n == 4) { /* 两个进程同时触发: 后到的核等在自旋锁上 */
			sys_panictest(n);
			sys_exit(1);
		}
		while (1)
			fprintf(STDOUT, "the other cpu is running\n");
	}
	if (n != 4)
		sys_sleep(3);
	sys_panictest(n);

	sys_kill(pid, SIGKILL);
	fprintf(STDERR, "panic: the kernel was built without PANIC_TEST=1\n");
	sys_exit(1);
}
