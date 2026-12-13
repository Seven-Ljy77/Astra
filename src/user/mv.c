/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * mv: 移动/重命名文件
 *   mv src dst        dst存在(且是普通文件)则被替换
 *   mv src... dir     移动到目录dir下, 文件名不变
 * 实现: 先link(src, dst)建立新的目录项, 再unlink(src), 文件数据不需要复制
 * 文件系统不允许对目录建立硬链接, 因此目录不能用mv移动
 */
#include "help.h"

static int file_type(char *path, uint32 *inum) // 不存在返回-1; inum非空时取得inode号
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		fd = sys_open(path, OPEN_WRITE); // 只能写方式打开的设备文件
	if (fd == (uint32)-1)
		return -1;
	file_stat_t st;
	int t = sys_fstat(fd, &st) == (uint32)-1 ? -1 : (int)st.type;
	if (t >= 0 && inum)
		*inum = st.inode_num;
	sys_close(fd);
	return t;
}

static int move(char *src, char *dst)
{
	uint32 src_ino = 0, dst_ino = 0;
	int st = file_type(src, &src_ino);
	if (st < 0) {
		fprintf(STDERR, "mv: cannot find %s\n", src);
		return -1;
	}
	if (st == TYPE_DIR) {
		fprintf(STDERR, "mv: %s is a directory (not supported)\n", src);
		return -1;
	}
	int dt = file_type(dst, &dst_ino);
	if (dt >= 0 && dst_ino == src_ino)
		return 0; /* 同一个文件(写法可能不同, 或者互为硬链接): 删掉目标就把它丢了 */
	if (dt == TYPE_DATA)
		sys_unlink(dst);
	if (sys_link(src, dst) == (uint32)-1) {
		fprintf(STDERR, "mv: cannot create %s\n", dst);
		return -1;
	}
	if (sys_unlink(src) == (uint32)-1) {
		fprintf(STDERR, "mv: cannot remove %s\n", src);
		return -1;
	}
	return 0;
}

void main(int argc, char *argv[])
{
	char path[MAXLEN_STR + 1];
	if (argc < 3) {
		fprintf(STDERR, "usage: mv src dst | mv src... dir\n");
		sys_exit(1);
	}
	char *dst = argv[argc - 1];
	int dst_is_dir = file_type(dst, 0) == TYPE_DIR;
	if (argc > 3 && !dst_is_dir) {
		fprintf(STDERR, "mv: %s is not a directory\n", dst);
		sys_exit(1);
	}

	int ret = 0;
	for (int i = 1; i < argc - 1; i++) {
		char *t = dst;
		if (dst_is_dir) {
			char *base = argv[i];
			for (char *p = argv[i]; *p; p++)
				if (*p == '/' && p[1] != '\0')
					base = p + 1;
			int dl = strlen(dst);
			if (dl + 1 + strlen(base) > MAXLEN_STR) {
				ret = 1;
				continue;
			}
			strcpy(path, dst);
			if (dl > 0 && path[dl - 1] != '/')
				path[dl++] = '/';
			strcpy(path + dl, base);
			t = path;
		}
		if (move(argv[i], t) < 0)
			ret = 1;
	}
	sys_exit(ret);
}
