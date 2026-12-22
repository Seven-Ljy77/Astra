/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* wc: 统计行数、单词数、字节数 (没有参数时读标准输入) */
#include "help.h"

static char buf[512];

static void count(uint32 fd, char *name)
{
	int lines = 0, words = 0, bytes = 0, in_word = 0;
	uint32 n;
	while ((n = sys_read(fd, sizeof(buf), buf)) > 0) {
		for (uint32 i = 0; i < n; i++) {
			bytes++;
			if (buf[i] == '\n')
				lines++;
			if (buf[i] == ' ' || buf[i] == '\n' || buf[i] == '\t') {
				in_word = 0;
			} else if (!in_word) {
				in_word = 1;
				words++;
			}
		}
	}
	fprintf(STDOUT, "%d %d %d %s\n", lines, words, bytes, name);
}

void main(int argc, char *argv[])
{
	if (argc == 1)
		count(STDIN, "");
	for (int i = 1; i < argc; i++) {
		uint32 fd = sys_open(argv[i], OPEN_READ);
		if (fd == (uint32)-1) {
			fprintf(STDERR, "wc: cannot open %s\n", argv[i]);
			sys_exit(1);
		}
		count(fd, argv[i]);
		sys_close(fd);
	}
	sys_exit(0);
}
