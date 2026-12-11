/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * uname: 显示系统信息
 *   uname       系统名
 *   uname -a    系统名 主机名 版本 构建信息 架构 CPU核数
 *   uname -r / -m / -n / -v   单独显示版本 / 架构 / 主机名 / 构建信息
 */
#include "help.h"

void main(int argc, char *argv[])
{
	utsname_t u;
	if (sys_uname(&u) != 0) {
		fprintf(STDERR, "uname: failed\n");
		sys_exit(1);
	}

	char opt = argc > 1 && argv[1][0] == '-' ? argv[1][1] : 's';
	switch (opt) {
	case 'a':
		fprintf(STDOUT, "%s %s %s %s %s (%d CPUs)\n", u.sysname, u.nodename, u.release, u.version, u.machine, u.ncpu);
		break;
	case 'r': fprintf(STDOUT, "%s\n", u.release); break;
	case 'm': fprintf(STDOUT, "%s\n", u.machine); break;
	case 'n': fprintf(STDOUT, "%s\n", u.nodename); break;
	case 'v': fprintf(STDOUT, "%s\n", u.version); break;
	case 's': fprintf(STDOUT, "%s\n", u.sysname); break;
	default:
		fprintf(STDERR, "usage: uname [-a|-s|-n|-r|-v|-m]\n");
		sys_exit(1);
	}
	sys_exit(0);
}
