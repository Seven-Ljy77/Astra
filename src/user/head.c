/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * head: 输出文件的前N行 (默认10行)
 *   head [-n N] [文件...]    没有文件时读标准输入, 可以用在管道里: ls /bin | head -n 3
 *   多个文件时, 每个文件前输出 "==> 文件名 <==" (和GNU head一致)
 */
#include "help.h"

static char buf[512];

/* 输出fd的前n行, 读够了就停止 (不必读完整个文件) */
static void head(uint32 fd, int n)
{
	if (n <= 0)
		return;
	uint32 len;
	while ((len = sys_read(fd, sizeof(buf), buf)) > 0) {
		uint32 i = 0;
		while (i < len && n > 0) {
			if (buf[i++] == '\n')
				n--;
		}
		sys_write(STDOUT, i, buf);
		if (n == 0)
			return;
	}
}

static int is_number(char *s)
{
	if (*s == '\0')
		return 0;
	for (; *s; s++)
		if (*s < '0' || *s > '9')
			return 0;
	return 1;
}

void main(int argc, char *argv[])
{
	int n = 10;
	int first = 1;

	if (argc >= 2 && strcmp(argv[1], "-n") == 0) {
		if (argc < 3 || !is_number(argv[2])) {
			fprintf(STDERR, "usage: head [-n N] [file...]\n");
			sys_exit(1);
		}
		n = atoi(argv[2]);
		first = 3;
	} else if (argc >= 2 && argv[1][0] == '-' && is_number(argv[1] + 1)) {
		n = atoi(argv[1] + 1); // 也支持 head -5 的写法
		first = 2;
	}

	if (first >= argc) {
		head(STDIN, n);
		sys_exit(0);
	}

	int ret = 0;
	int nfiles = argc - first;
	for (int i = first; i < argc; i++) {
		uint32 fd = sys_open(argv[i], OPEN_READ);
		file_stat_t st;
		if (fd == (uint32)-1 || sys_fstat(fd, &st) == (uint32)-1 || st.type == TYPE_DIR) {
			fprintf(STDERR, "head: cannot read %s\n", argv[i]);
			if (fd != (uint32)-1)
				sys_close(fd);
			ret = 1;
			continue;
		}
		if (nfiles > 1)
			fprintf(STDOUT, "%s==> %s <==\n", i == first ? "" : "\n", argv[i]);
		head(fd, n);
		sys_close(fd);
	}
	sys_exit(ret);
}
