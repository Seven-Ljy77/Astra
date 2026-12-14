/*
 * 来源: 本项目原创，多块目录的测试。GPL v2。
 */
/*
	测试十九 (Astra拓展) 目录占多个块
	一个块只能放64个目录项。这里检查超过一个块之后: 创建、查找、读目录、删除后复用槽位、
	非空判断、超过10个直接块(用到索引块)、由深处目录反查路径、ls列出全部内容
*/
#include "help.h"

#define NFILE   300  // /bigdir里的文件数 (连同"."和".."占5个块)
#define NLINK   700  // /bigdir里追加的硬链接数 (目录超过10个块, 用到一级索引块)
#define DESIZE  ((uint32)sizeof(dentry_t))

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 生成"<前缀><三位数字>", 例如 name_of(buf, "/bigdir/f", 7) 得到 /bigdir/f007 */
static char *name_of(char *buf, const char *prefix, int i)
{
	int n = strlen(prefix);
	strcpy(buf, prefix);
	buf[n] = '0' + i / 100;
	buf[n + 1] = '0' + i / 10 % 10;
	buf[n + 2] = '0' + i % 10;
	buf[n + 3] = 0;
	return buf;
}

static int exists(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	sys_close(fd);
	return 1;
}

static int create_with_number(char *path, int value)
{
	uint32 fd = sys_open(path, OPEN_CREATE | OPEN_WRITE);
	if (fd == (uint32)-1)
		return 0;
	int ok = sys_write(fd, sizeof(value), &value) == sizeof(value);
	sys_close(fd);
	return ok;
}

static int number_in(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return -1;
	int value = -1;
	if (sys_read(fd, sizeof(value), &value) != sizeof(value))
		value = -1;
	sys_close(fd);
	return value;
}

static uint32 dir_size(char *path)
{
	file_stat_t st;
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	uint32 size = sys_fstat(fd, &st) == 0 ? st.size : 0;
	sys_close(fd);
	return size;
}

/* 运行ls并数它输出的行数 */
static int ls_lines(char *dir)
{
	uint32 p[2];
	if (sys_pipe(p) != 0)
		return -1;
	int child = (int)sys_fork();
	if (child == 0) {
		char *argv[] = {"ls", dir, 0};
		sys_dup2(p[1], STDOUT);
		sys_close(p[0]);
		sys_close(p[1]);
		sys_exec("/bin/ls", argv);
		sys_exit(1);
	}
	sys_close(p[1]);
	static char buf[512];
	int lines = 0;
	uint32 n;
	while ((n = sys_read(p[0], sizeof(buf), buf)) != 0 && n != (uint32)-1)
		for (uint32 i = 0; i < n; i++)
			lines += buf[i] == '\n';
	sys_close(p[0]);
	uint32 state = 1;
	sys_wait(&state);
	return state == 0 ? lines : -1;
}

void main(int argc, char *argv[])
{
	char path[64], other[64];
	int i, ok;
	static dentry_t de[NFILE + 2];

	fprintf(STDOUT, "test_19: directories larger than one block\n");

	/* 1. 创建与查找 */
	check(sys_mkdir("/bigdir") == 0, "mkdir /bigdir");
	for (i = 0; i < NFILE; i++)
		if (!create_with_number(name_of(path, "/bigdir/f", i), i))
			break;
	if (i != NFILE)
		fprintf(STDOUT, "       created only %d of %d files\n", i, NFILE);
	check(i == NFILE, "create 300 files in one directory");
	for (ok = 1, i = 0; i < NFILE && ok; i++)
		ok = number_in(name_of(path, "/bigdir/f", i)) == i;
	check(ok, "every file can be found again and has its own content");
	check(sys_open("/bigdir/f999", OPEN_READ) == (uint32)-1, "a name that does not exist is not found");
	check(sys_link("/bigdir/f000", "/bigdir/f299") != 0, "a duplicate name in a later block is rejected");
	check(dir_size("/bigdir") == (NFILE + 2) * DESIZE, "directory size covers all entries");

	/* 2. 读目录 */
	uint32 fd = sys_open("/bigdir", OPEN_READ);
	uint32 len = sys_get_dentries(fd, de, sizeof(de));
	sys_close(fd);
	check(len == (NFILE + 2) * DESIZE, "get_dentries returns every entry");
	check(ls_lines("/bigdir") == NFILE, "ls lists all 300 files");

	/* 3. 删除后空出的槽位被复用, 目录不再变大 */
	uint32 before = dir_size("/bigdir");
	for (ok = 1, i = 50; i < 250 && ok; i++)
		ok = sys_unlink(name_of(path, "/bigdir/f", i)) == 0;
	for (i = 50; i < 250 && ok; i++)
		ok = !exists(name_of(path, "/bigdir/f", i));
	check(ok, "unlink 200 files from the middle");
	for (ok = 1, i = 50; i < 250 && ok; i++)
		ok = create_with_number(name_of(path, "/bigdir/g", i), i + 1000);
	for (i = 50; i < 250 && ok; i++)
		ok = number_in(name_of(path, "/bigdir/g", i)) == i + 1000;
	check(ok && dir_size("/bigdir") == before, "new files reuse the free slots");

	/* 4. 超过10个直接块 */
	for (ok = 1, i = 0; i < NLINK && ok; i++)
		ok = sys_link("/bigdir/f000", name_of(path, "/bigdir/h", i)) == 0;
	check(ok, "add 700 hard links (the directory needs an index block)");
	check(dir_size("/bigdir") == (NFILE + 2 + NLINK) * DESIZE, "directory size is larger than 10 blocks");
	check(number_in(name_of(path, "/bigdir/h", NLINK - 1)) == 0, "lookup in an indirect block");

	/* 5. 位于靠后的块里的子目录: 进入它, 再反查它的路径 */
	check(sys_mkdir("/bigdir/sub") == 0 && sys_chdir("/bigdir/sub") == 0, "mkdir and chdir far into the directory");
	char cwd[64];
	int cl = sys_getcwd(cwd, sizeof(cwd));
	check(cl > 0 && strcmp(cwd, "/bigdir/sub") == 0, "getcwd finds the name in a later block");
	sys_chdir("/");

	/* 6. 清空之后才能删除; 最后剩下的那一项不在第一个块里 */
	check(sys_unlink("/bigdir/sub") == 0, "remove the subdirectory");
	for (i = 0; i < NLINK - 1; i++)
		sys_unlink(name_of(path, "/bigdir/h", i));
	for (i = 0; i < NFILE; i++)
		sys_unlink(name_of(path, "/bigdir/f", i));
	for (i = 50; i < 250; i++)
		sys_unlink(name_of(path, "/bigdir/g", i));
	check(sys_unlink("/bigdir") != 0, "a directory with one entry in a later block cannot be removed");
	check(sys_unlink(name_of(path, "/bigdir/h", NLINK - 1)) == 0 && sys_unlink("/bigdir") == 0,
		  "the emptied directory can be removed");

	/* 7. 留一个两块的目录在磁盘上, 供 make fsck 检查 */
	ok = sys_mkdir("/bigkeep") == 0;
	for (i = 0; i < 100 && ok; i++)
		ok = create_with_number(name_of(other, "/bigkeep/k", i), i);
	check(ok, "leave a two-block directory behind for fsck");

	if (fails == 0)
		fprintf(STDOUT, "test_19: all checks passed\n");
	else
		fprintf(STDOUT, "test_19: %d checks failed\n", fails);
	sys_exit(fails != 0);
}
