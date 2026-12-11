/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* echo: 打印参数 */
#include "help.h"

void main(int argc, char *argv[])
{
	for (int i = 1; i < argc; i++)
		fprintf(STDOUT, "%s%s", argv[i], i + 1 < argc ? " " : "");
	fprintf(STDOUT, "\n");
	sys_exit(0);
}
