/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/* ls: 列出目录内容 (名字, 类型, 大小, inode号); 参数是文件时只显示这个文件 */
#include "help.h"

static char *type_name[] = {"file", "dir", "dev"}; // 对应 TYPE_DATA/TYPE_DIR/TYPE_DIVICE

/* 一个目录项的信息; 先全部收集, 算出各列的宽度后再统一输出, 这样名字长短不一时各列也能对齐 */
typedef struct {
	char name[MAXLEN_FILENAME];
	uint32 type, size, inum;
} entry_t;

#define MAX_ENTRIES 256
static entry_t ents[MAX_ENTRIES];
static int nent;

static int stat_entry(char *path, char *name)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		fd = sys_open(path, OPEN_WRITE); // /dev/stdout等设备只能写方式打开
	file_stat_t st;
	if (fd == (uint32)-1 || sys_fstat(fd, &st) == (uint32)-1) {
		fprintf(STDERR, "ls: cannot stat %s\n", path);
		if (fd != (uint32)-1)
			sys_close(fd);
		return -1;
	}
	sys_close(fd);
	if (nent == MAX_ENTRIES)
		return -1;
	entry_t *e = &ents[nent++];
	int n = 0;
	for (; name[n] && n < MAXLEN_FILENAME - 1; n++)
		e->name[n] = name[n];
	e->name[n] = 0;
	e->type = st.type;
	e->size = st.size;
	e->inum = st.inode_num;
	return 0;
}

static int digits(uint32 n)
{
	int d = 1;
	while (n >= 10) {
		n /= 10;
		d++;
	}
	return d;
}

/* 把s追加到line, 再用空格补到width个字符 */
static int append(char *line, int pos, char *s, int width)
{
	int n = 0;
	for (; s[n]; n++)
		line[pos++] = s[n];
	for (; n < width; n++)
		line[pos++] = ' ';
	return pos;
}

static void print_all(void)
{
	int name_w = 0, size_w = 1;
	for (int i = 0; i < nent; i++) {
		int l = strlen(ents[i].name);
		if (l > name_w)
			name_w = l;
		if (digits(ents[i].size) > size_w)
			size_w = digits(ents[i].size);
	}
	for (int i = 0; i < nent; i++) {
		entry_t *e = &ents[i];
		char line[MAXLEN_FILENAME + 64], num[12];
		int pos = append(line, 0, e->name, name_w + 2);
		pos = append(line, pos, e->type < 3 ? type_name[e->type] : "?", 6);
		pos = append(line, pos, "size=", 0);
		/* 大小右对齐 */
		int k = 0, d = digits(e->size);
		for (uint32 v = e->size, j = d; j > 0; j--, v /= 10)
			num[j - 1] = '0' + v % 10;
		num[d] = 0;
		for (k = d; k < size_w; k++)
			line[pos++] = ' ';
		pos = append(line, pos, num, 0);
		pos = append(line, pos, "  inum=", 0);
		d = digits(e->inum);
		for (uint32 v = e->inum, j = d; j > 0; j--, v /= 10)
			num[j - 1] = '0' + v % 10;
		num[d] = 0;
		pos = append(line, pos, num, 0);
		line[pos++] = '\n';
		sys_write(STDOUT, pos, line); // 一行只写一次, 输出到管道时不会和别的进程交错
	}
}

void main(int argc, char *argv[])
{
	char *dir = argc > 1 ? argv[1] : ".";
	static dentry_t de[MAX_ENTRIES];
	char path[MAXLEN_STR + 1];

	uint32 fd = sys_open(dir, OPEN_READ);
	file_stat_t st;
	if (fd == (uint32)-1 || sys_fstat(fd, &st) == (uint32)-1) {
		fprintf(STDERR, "ls: cannot open %s\n", dir);
		sys_exit(1);
	}

	if (st.type != TYPE_DIR) {
		sys_close(fd);
		if (stat_entry(dir, dir) == 0)
			print_all();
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
		stat_entry(path, de[i].name);
	}
	print_all();
	sys_exit(0);
}
