/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * free: 显示物理内存使用情况 (单位KB)
 * Astra把物理内存分成两个区域: 内核区(页表、内核栈、管道等)和用户区(用户进程的页面)
 * 另外显示写时复制和懒分配的累计缺页次数
 */
#include "help.h"

static void row(char *name, uint32 total, uint32 free)
{
	put_col(STDOUT, name, 8);
	put_num(STDOUT, (int)(total * 4), 10);
	put_num(STDOUT, (int)((total - free) * 4), 10);
	put_num(STDOUT, (int)(free * 4), 10);
	fprintf(STDOUT, "\n");
}

void main(int argc, char *argv[])
{
	memstat_t m;
	if (sys_memstat(&m) != 0) {
		fprintf(STDERR, "free: failed\n");
		sys_exit(1);
	}
	fprintf(STDOUT, "(KB)         total      used      free\n");
	row("kernel", m.total_kernel_pages, m.free_kernel_pages);
	row("user", m.total_user_pages, m.free_user_pages);
	row("Mem", m.total_kernel_pages + m.total_user_pages, m.free_kernel_pages + m.free_user_pages);
	fprintf(STDOUT, "buffer cache borrows %d KB of user memory (counted as free)\n", (int)(m.cached_user_pages * 4));
	fprintf(STDOUT, "page faults: %d copy-on-write, %d lazy allocation\n", (int)m.cow_faults, (int)m.lazy_faults);
	sys_exit(0);
}
