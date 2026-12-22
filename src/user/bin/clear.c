/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* clear: 清屏 (发送ANSI转义序列: 清除整个屏幕并把光标移到左上角) */
#include "help.h"

void main(int argc, char *argv[])
{
	fprintf(STDOUT, "\033[2J\033[H");
	sys_exit(0);
}
