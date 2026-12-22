/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * uptime: 系统已经运行的时间, 以及当前的进程数
 */
#include "help.h"

void main(int argc, char *argv[])
{
	uint64 ticks = sys_uptime();     // 1个滴答 = 0.1秒
	uint64 sec = ticks / 10;

	int nproc = 0, nrun = 0;
	procinfo_t info;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++) {
		if (info.pid == 0 || info.state == 4)
			continue;
		nproc++;
		if (info.state == 1 || info.state == 2)
			nrun++;
	}

	fprintf(STDOUT, "up ");
	if (sec >= 3600)
		fprintf(STDOUT, "%d h ", (int)(sec / 3600));
	if (sec >= 60)
		fprintf(STDOUT, "%d min ", (int)(sec / 60 % 60));
	fprintf(STDOUT, "%d.%d s, %d processes (%d running or runnable)\n",
		(int)(sec % 60), (int)(ticks % 10), nproc, nrun);
	sys_exit(0);
}
