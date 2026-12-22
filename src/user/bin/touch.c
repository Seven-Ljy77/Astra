/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * touch: 文件不存在时创建一个空文件
 * 文件系统的inode不记录时间戳, 所以对已经存在的文件什么也不做 (只检查它能否打开)
 */
#include "help.h"

void main(int argc, char *argv[])
{
	if (argc < 2) {
		fprintf(STDERR, "usage: touch file...\n");
		sys_exit(1);
	}
	int ret = 0;
	for (int i = 1; i < argc; i++) {
		uint32 fd = sys_open(argv[i], OPEN_READ);           // 已经存在 (文件或目录)
		if (fd == (uint32)-1)
			fd = sys_open(argv[i], OPEN_CREATE | OPEN_WRITE); // 不存在: 创建空文件
		if (fd == (uint32)-1) {
			fprintf(STDERR, "touch: cannot touch %s\n", argv[i]);
			ret = 1;
			continue;
		}
		sys_close(fd);
	}
	sys_exit(ret);
}
