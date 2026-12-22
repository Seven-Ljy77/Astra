/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * ps: 列出所有进程
 *   PID   进程号        PPID  父进程号      PGID 进程组号     S  状态(R运行 r就绪 S睡眠 Z僵尸)
 *   PRI   MLFQ当前级别  TIME  累计CPU时间(秒)  VSZ  地址空间大小(KB)  NAME 程序名
 * 从进程表的第0个槽位开始逐个读取(sys_procinfo), 直到越界
 */
#include "help.h"

void main(int argc, char *argv[])
{
	static char *state_name[] = {"-", "r", "R", "S", "Z", "T"}; /* T: 被停止 (作业控制) */
	procinfo_t info;

	fprintf(STDOUT, "  PID  PPID  PGID S PRI   TIME      VSZ NAME\n");
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++) {
		if (info.pid == 0)
			continue;
		put_num(STDOUT, info.pid, 5);
		put_num(STDOUT, info.ppid, 6);
		put_num(STDOUT, info.pgid, 6);
		fprintf(STDOUT, " %s", info.state >= 0 && info.state <= 5 ? state_name[info.state] : "?");
		put_num(STDOUT, info.prio, 4);
		// 1个滴答 = 0.1秒
		put_num(STDOUT, (int)(info.cpu_ticks / 10), 5);
		fprintf(STDOUT, ".%d", (int)(info.cpu_ticks % 10));
		put_num(STDOUT, (int)(info.vsz_pages * 4), 9);
		fprintf(STDOUT, " %s\n", info.name[0] ? info.name : "(init)");
	}
	sys_exit(0);
}
