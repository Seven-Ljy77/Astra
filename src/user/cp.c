/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * cp: 复制文件
 *   cp src dst        dst不存在则创建, 存在则覆盖
 *   cp src... dir     复制到目录dir下, 文件名不变
 * 只复制普通文件 (不支持目录的递归复制)
 */
#include "help.h"

static char buf[4096];

static int is_dir(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	file_stat_t st;
	int r = sys_fstat(fd, &st) != (uint32)-1 && st.type == TYPE_DIR;
	sys_close(fd);
	return r;
}

/* 目标是目录时, 拼出 dir/basename(src) */
static char *target_path(char *src, char *dst, char *out)
{
	if (!is_dir(dst))
		return dst;
	char *base = src;
	for (char *p = src; *p; p++)
		if (*p == '/' && p[1] != '\0')
			base = p + 1;
	int dl = strlen(dst);
	if (dl + 1 + strlen(base) > MAXLEN_STR)
		return NULL;
	strcpy(out, dst);
	if (dl > 0 && out[dl - 1] != '/')
		out[dl++] = '/';
	strcpy(out + dl, base);
	return out;
}

static int copy(char *src, char *dst)
{
	uint32 in = sys_open(src, OPEN_READ);
	file_stat_t st;
	if (in == (uint32)-1 || sys_fstat(in, &st) == (uint32)-1 || st.type != TYPE_DATA) {
		fprintf(STDERR, "cp: %s is not a regular file\n", src);
		if (in != (uint32)-1)
			sys_close(in);
		return -1;
	}

	/* 目标和源是同一个文件(路径写法不同, 或者互为硬链接)时, 清空目标就把源也清掉了 */
	file_stat_t dst_st;
	uint32 probe = sys_open(dst, OPEN_READ);
	if (probe != (uint32)-1) {
		int same = sys_fstat(probe, &dst_st) != (uint32)-1 && dst_st.inode_num == st.inode_num;
		sys_close(probe);
		if (same) {
			fprintf(STDERR, "cp: %s and %s are the same file\n", src, dst);
			sys_close(in);
			return -1;
		}
	}
	uint32 out = sys_open(dst, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	if (out == (uint32)-1) {
		fprintf(STDERR, "cp: cannot create %s\n", dst);
		sys_close(in);
		return -1;
	}

	uint32 n;
	int ret = 0;
	while ((n = sys_read(in, sizeof(buf), buf)) > 0) {
		if (sys_write(out, n, buf) != n) {
			fprintf(STDERR, "cp: write error on %s\n", dst);
			ret = -1;
			break;
		}
	}
	sys_close(in);
	sys_close(out);
	return ret;
}

void main(int argc, char *argv[])
{
	char path[MAXLEN_STR + 1];
	if (argc < 3) {
		fprintf(STDERR, "usage: cp src dst | cp src... dir\n");
		sys_exit(1);
	}
	char *dst = argv[argc - 1];
	if (argc > 3 && !is_dir(dst)) {
		fprintf(STDERR, "cp: %s is not a directory\n", dst);
		sys_exit(1);
	}

	int ret = 0;
	for (int i = 1; i < argc - 1; i++) {
		char *t = target_path(argv[i], dst, path);
		if (t == NULL || strcmp(t, argv[i]) == 0) {
			fprintf(STDERR, "cp: bad target for %s\n", argv[i]);
			ret = 1;
			continue;
		}
		if (copy(argv[i], t) < 0)
			ret = 1;
	}
	sys_exit(ret);
}
