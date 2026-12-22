/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* grep: 输出包含给定子串的行 (没有文件参数时读标准输入); 退出码: 有匹配为0, 没有匹配或出错为1 */
#include "help.h"

static char buf[512];
static char line[512];
static int matched;

static int contains(char *s, char *pat)
{
	int pl = strlen(pat);
	for (; *s; s++) {
		if (strncmp(s, pat, pl) == 0)
			return 1;
	}
	return 0;
}

static void grep(uint32 fd, char *pat)
{
	int len = 0;
	uint32 n;
	while ((n = sys_read(fd, sizeof(buf), buf)) > 0) {
		for (uint32 i = 0; i < n; i++) {
			if (buf[i] == '\n' || len == (int)sizeof(line) - 2) {
				line[len] = '\0';
				if (contains(line, pat)) {
					fprintf(STDOUT, "%s\n", line);
					matched = 1;
				}
				len = 0;
				if (buf[i] == '\n')
					continue;
			}
			line[len++] = buf[i];
		}
	}
	if (len > 0) {
		line[len] = '\0';
		if (contains(line, pat)) {
			fprintf(STDOUT, "%s\n", line);
			matched = 1;
		}
	}
}

void main(int argc, char *argv[])
{
	if (argc < 2) {
		fprintf(STDERR, "usage: grep pattern [file ...]\n");
		sys_exit(1);
	}
	if (argc == 2)
		grep(STDIN, argv[1]);
	for (int i = 2; i < argc; i++) {
		uint32 fd = sys_open(argv[i], OPEN_READ);
		if (fd == (uint32)-1) {
			fprintf(STDERR, "grep: cannot open %s\n", argv[i]);
			sys_exit(1);
		}
		grep(fd, argv[1]);
		sys_close(fd);
	}
	sys_exit(!matched);
}
