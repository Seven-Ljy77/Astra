/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * sleep: 睡眠一段时间
 *   sleep N      睡眠N秒
 *   sleep N.M    支持一位小数 (时钟滴答是0.1秒)
 * 可以配合后台任务测试kill: sleep 100 &
 */
#include "help.h"

void main(int argc, char *argv[])
{
	if (argc != 2) {
		fprintf(STDERR, "usage: sleep seconds\n");
		sys_exit(1);
	}
	char *s = argv[1];
	int ticks = 0, digits = 0;
	for (; *s >= '0' && *s <= '9'; s++, digits++)
		ticks = ticks * 10 + (*s - '0');
	ticks *= 10;
	if (*s == '.' && s[1] >= '0' && s[1] <= '9') {
		ticks += s[1] - '0';
		s += 2;
		digits++;
	}
	if (digits == 0 || *s != '\0') {
		fprintf(STDERR, "sleep: invalid time '%s'\n", argv[1]);
		sys_exit(1);
	}
	sys_sleep(ticks);
	sys_exit(0);
}
