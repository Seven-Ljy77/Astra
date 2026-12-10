/*
 * kill: 终止进程
 *   kill pid...
 * 内核只给目标进程打上killed标记并唤醒它, 目标进程在返回用户态之前自己退出 (退出码-1)
 */
#include "help.h"

void main(int argc, char *argv[])
{
	if (argc < 2) {
		fprintf(STDERR, "usage: kill pid...\n");
		sys_exit(1);
	}
	int ret = 0;
	for (int i = 1; i < argc; i++) {
		int pid = atoi(argv[i]);
		if (pid <= 0 || sys_kill(pid) != 0) {
			fprintf(STDERR, "kill: (%s) no such process or not permitted\n", argv[i]);
			ret = 1;
		}
	}
	sys_exit(ret);
}
