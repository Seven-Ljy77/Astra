/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* cat: 把文件(没有参数时是标准输入)的内容输出到标准输出 */
#include "help.h"

static char buf[512];

static int cat(uint32 fd)
{
	uint32 n;
	while ((n = sys_read(fd, sizeof(buf), buf)) > 0) {
		if (sys_write(STDOUT, n, buf) != n)
			return -1;
	}
	return 0;
}

void main(int argc, char *argv[])
{
	if (argc == 1)
		sys_exit(cat(STDIN) < 0);

	for (int i = 1; i < argc; i++) {
		uint32 fd = sys_open(argv[i], OPEN_READ);
		if (fd == (uint32)-1) {
			fprintf(STDERR, "cat: cannot open %s\n", argv[i]);
			sys_exit(1);
		}
		cat(fd);
		sys_close(fd);
	}
	sys_exit(0);
}
