/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* mkdir: 创建目录 */
#include "help.h"

void main(int argc, char *argv[])
{
	int ret = 0;
	for (int i = 1; i < argc; i++) {
		if (sys_mkdir(argv[i]) == (uint32)-1) {
			fprintf(STDERR, "mkdir: cannot create %s\n", argv[i]);
			ret = 1;
		}
	}
	sys_exit(ret);
}
