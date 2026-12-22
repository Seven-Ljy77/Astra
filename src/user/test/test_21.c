/*
 * 来源: 本项目原创，rename系统调用的测试。GPL v2。
 */
/*
	测试二十一 (Astra拓展) 原子的rename
	基本语义(覆盖已有目标、同一个文件、各种失败时什么都不改)、跨目录、打开着的旧目标、
	原子性: 另一个进程在任何时刻打开目标都能看到旧版本或新版本之一, 不会"文件不存在"
*/
#include "help.h"

#define ROUNDS 300

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static int do_rename(char *from, char *to)
{
	return (int)sys_rename(from, to);
}

static int make_file(char *path, char *content)
{
	uint32 fd = sys_open(path, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	if (fd == (uint32)-1)
		return 0;
	int ok = sys_write(fd, strlen(content), content) == (uint32)strlen(content);
	sys_close(fd);
	return ok;
}

static int read_into(uint32 fd, char *buf, int size)
{
	uint32 n = sys_read(fd, size - 1, buf);
	if (n >= (uint32)size)
		return 0;
	buf[n] = 0;
	return 1;
}

static int holds(char *path, char *want)
{
	char buf[64];
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	int ok = read_into(fd, buf, sizeof(buf)) && strcmp(buf, want) == 0;
	sys_close(fd);
	return ok;
}

static int exists(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	sys_close(fd);
	return 1;
}

static statfs_t fs_now(void)
{
	statfs_t st;
	sys_statfs(&st);
	return st;
}

/* 子进程: 在两个目录之间来回改名自己的文件, 中途删建别的文件 */
static void shuffle(char *a, char *b, char *scratch)
{
	int bad = 0;
	for (int i = 0; i < ROUNDS; i++) {
		bad += do_rename(a, b) != 0;
		make_file(scratch, "x");
		sys_unlink(scratch);
		bad += do_rename(b, a) != 0;
	}
	sys_exit(bad != 0);
}

void main(int argc, char *argv[])
{
	fprintf(STDOUT, "test_21: atomic rename\n");
	sys_mkdir("/t21");
	sys_mkdir("/t21/d1");
	sys_mkdir("/t21/d2");

	/* 1. 基本 */
	make_file("/t21/a", "aaa");
	check(do_rename("/t21/a", "/t21/b") == 0 && !exists("/t21/a") && holds("/t21/b", "aaa"), "rename a file");

	/* 2. 覆盖已有的目标 */
	statfs_t before = fs_now();
	make_file("/t21/old", "old");
	make_file("/t21/new", "new");
	check(do_rename("/t21/new", "/t21/old") == 0 && !exists("/t21/new") && holds("/t21/old", "new"),
		  "rename replaces an existing target");
	statfs_t after = fs_now();
	check(after.free_inodes == before.free_inodes - 1 && after.free_blocks == before.free_blocks - 1,
		  "the replaced file's inode and block are freed");
	make_file("/t21/new", "newer");
	sys_link("/t21/old", "/t21/old2");
	check(do_rename("/t21/new", "/t21/old") == 0 && holds("/t21/old2", "new") && holds("/t21/old", "newer"),
		  "a hard link to the replaced target keeps the old content");

	/* 3. 源和目标是同一个文件: 什么都不做 */
	sys_link("/t21/b", "/t21/b2");
	check(do_rename("/t21/b", "/t21/b") == 0 && holds("/t21/b", "aaa"), "rename onto itself keeps the file");
	check(do_rename("/t21/b", "/t21/b2") == 0 && exists("/t21/b") && exists("/t21/b2"),
		  "rename between two links of one file keeps both");

	/* 4. 失败时什么都不改 */
	check(do_rename("/t21/missing", "/t21/b") != 0 && holds("/t21/b", "aaa"), "missing source: target untouched");
	check(do_rename("/t21/b", "/t21/d1") != 0 && exists("/t21/b"), "target is a directory: rejected");
	check(do_rename("/t21/d1", "/t21/e") != 0 && !exists("/t21/e"), "source is a directory: rejected");
	check(do_rename("/t21/b", "/t21/nodir/x") != 0 && exists("/t21/b"), "missing target directory: rejected");
	check(do_rename("/t21/b", "/t21/.") != 0 && do_rename("/t21/b", "/t21/..") != 0 && exists("/t21/b"),
		  "\".\" and \"..\" are rejected");
	/* 目标是源所在目录或它的祖先: 不能自己等自己的锁 */
	make_file("/t21/d1/f", "f");
	check(do_rename("/t21/d1/f", "/t21/d1") != 0 && do_rename("/t21/d1/f", "/t21") != 0 && holds("/t21/d1/f", "f"),
		  "target is the parent or grandparent directory: rejected without hanging");

	/* 5. 跨目录 */
	check(do_rename("/t21/d1/f", "/t21/d2/g") == 0 && !exists("/t21/d1/f") && holds("/t21/d2/g", "f"),
		  "rename into another directory");
	sys_mkdir("/t21/gone");
	sys_chdir("/t21/gone");
	sys_unlink("/t21/gone");
	check(do_rename("/t21/d2/g", "g") != 0 && holds("/t21/d2/g", "f"), "cannot rename into a removed directory");
	sys_chdir("/");

	/* 6. 被覆盖的目标还开着: 读到旧内容, 关闭后才归还 */
	make_file("/t21/open", "still here");
	make_file("/t21/next", "next");
	before = fs_now();
	uint32 fd = sys_open("/t21/open", OPEN_READ);
	do_rename("/t21/next", "/t21/open");
	char buf[64];
	int kept = read_into(fd, buf, sizeof(buf)) && strcmp(buf, "still here") == 0 &&
			   fs_now().free_inodes == before.free_inodes;
	sys_close(fd);
	check(kept && fs_now().free_inodes == before.free_inodes + 1, "an open replaced file stays until closed");

	/* 7. 原子性: 一边反复"写临时文件再改名", 一边反复打开目标 */
	make_file("/t21/conf", "version-0");
	int child = (int)sys_fork();
	if (child == 0) {
		for (int i = 0; i < ROUNDS; i++) {
			make_file("/t21/conf.tmp", i % 2 ? "version-1" : "version-2");
			do_rename("/t21/conf.tmp", "/t21/conf");
		}
		sys_exit(0);
	}
	int reads = 0, missing = 0, broken = 0;
	uint32 status;
	while (sys_waitpid(child, &status, WAIT_NOHANG) == 0) {
		fd = sys_open("/t21/conf", OPEN_READ);
		if (fd == (uint32)-1) {
			missing++;
			continue;
		}
		if (!read_into(fd, buf, sizeof(buf)) || strncmp(buf, "version-", 8) != 0)
			broken++;
		sys_close(fd);
		reads++;
	}
	if (missing || broken)
		fprintf(STDOUT, "       %d reads, target missing %d times, bad content %d times\n", reads, missing, broken);
	check(reads > 0 && missing == 0 && broken == 0, "readers always find the old or the new version");

	/* 8. 两个进程反方向改名, 同时删建文件: 不死锁 */
	make_file("/t21/d1/p", "p");
	make_file("/t21/d2/q", "q");
	int c1 = (int)sys_fork();
	if (c1 == 0)
		shuffle("/t21/d1/p", "/t21/d2/p", "/t21/d1/s1");
	int c2 = (int)sys_fork();
	if (c2 == 0)
		shuffle("/t21/d2/q", "/t21/d1/q", "/t21/d2/s2");
	uint32 s1 = 1, s2 = 1;
	sys_waitpid(c1, &s1, 0);
	sys_waitpid(c2, &s2, 0);
	check(s1 == 0 && s2 == 0 && holds("/t21/d1/p", "p") && holds("/t21/d2/q", "q"),
		  "opposite renames between two directories do not deadlock");

	if (fails == 0)
		fprintf(STDOUT, "test_21: all checks passed\n");
	else
		fprintf(STDOUT, "test_21: %d checks failed\n", fails);
	sys_exit(fails != 0);
}
