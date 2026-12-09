/* ls: 列出目录内容 (名字, 类型, 大小, inode号); 参数是文件时只显示这个文件 */
#include "help.h"

static char *type_name[] = {"file", "dir", "dev"}; // 对应 TYPE_DATA/TYPE_DIR/TYPE_DIVICE

static void show(char *path, char *name)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		fd = sys_open(path, OPEN_WRITE); // /dev/stdout等设备只能写方式打开
	file_stat_t st;
	if (fd == (uint32)-1 || sys_fstat(fd, &st) == (uint32)-1) {
		fprintf(STDERR, "ls: cannot stat %s\n", path);
		if (fd != (uint32)-1)
			sys_close(fd);
		return;
	}
	fprintf(STDOUT, "%s\t%s\tsize=%d\tinum=%d\n", name, type_name[st.type], st.size, st.inode_num);
	sys_close(fd);
}

void main(int argc, char *argv[])
{
	char *dir = argc > 1 ? argv[1] : ".";
	static dentry_t de[64];
	char path[MAXLEN_STR + 1];

	uint32 fd = sys_open(dir, OPEN_READ);
	file_stat_t st;
	if (fd == (uint32)-1 || sys_fstat(fd, &st) == (uint32)-1) {
		fprintf(STDERR, "ls: cannot open %s\n", dir);
		sys_exit(1);
	}

	if (st.type != TYPE_DIR) {
		show(dir, dir);
		sys_exit(0);
	}

	uint32 len = sys_get_dentries(fd, de, sizeof(de));
	sys_close(fd);
	for (uint32 i = 0; i < len / sizeof(dentry_t); i++) {
		if (strcmp(de[i].name, ".") == 0 || strcmp(de[i].name, "..") == 0)
			continue;
		int dl = strlen(dir);
		if (dl + 1 + strlen(de[i].name) + 1 > (int)sizeof(path))
			continue;
		strcpy(path, dir);
		path[dl] = '/';
		strcpy(path + dl + 1, de[i].name);
		show(path, de[i].name);
	}
	sys_exit(0);
}
