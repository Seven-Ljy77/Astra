/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* rm: 删除文件或空目录 (解除硬链接) */
#include "help.h"

void main(int argc, char *argv[])
{
	int ret = 0;
	for (int i = 1; i < argc; i++) {
		if (sys_unlink(argv[i]) == (uint32)-1) {
			fprintf(STDERR, "rm: cannot remove %s\n", argv[i]);
			ret = 1;
		}
	}
	sys_exit(ret);
}
