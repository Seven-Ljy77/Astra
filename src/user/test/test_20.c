/*
 * 来源: 本项目原创，打开标志 O_TRUNC / O_APPEND 的测试。GPL v2。
 */
/*
	测试二十 (Astra拓展) 打开时清空与追加写
	清空: 文件还是原来那个inode(硬链接看到同样的内容), 数据块归还, 只读打开和设备文件不受影响
	追加: 每次写入都在当时的末尾, 多个进程同时追加不互相覆盖
	以及用到它们的程序: sh的 > 和 >>, cp
*/
#include "help.h"

#define NREC    200   // 每个进程追加的记录数
#define RECSIZE 16

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static int put(uint32 fd, char *s)
{
	return sys_write(fd, strlen(s), s) == (uint32)strlen(s);
}

static void make_file(char *path, char *content)
{
	sys_unlink(path);
	uint32 fd = sys_open(path, OPEN_CREATE | OPEN_WRITE);
	put(fd, content);
	sys_close(fd);
}

/* 文件内容是否恰好是want */
static int holds(char *path, char *want)
{
	static char buf[256];
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	uint32 n = sys_read(fd, sizeof(buf) - 1, buf);
	sys_close(fd);
	if (n >= sizeof(buf))
		return 0;
	buf[n] = 0;
	return strcmp(buf, want) == 0;
}

static file_stat_t stat_of(char *path)
{
	file_stat_t st = {0};
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd != (uint32)-1) {
		sys_fstat(fd, &st);
		sys_close(fd);
	}
	return st;
}

static uint32 free_blocks(void)
{
	statfs_t st;
	sys_statfs(&st);
	return st.free_blocks;
}

/* 用管道把脚本交给 /bin/sh 执行 (提示符和回显丢掉) */
static void run_sh(char *script)
{
	uint32 fds[2], status;
	sys_pipe(fds);
	if (sys_fork() == 0) {
		sys_dup2(fds[0], STDIN);
		sys_close(fds[0]);
		sys_close(fds[1]);
		uint32 null = sys_open("/dev/null", OPEN_WRITE);
		sys_dup2(null, STDOUT);
		sys_close(null);
		char *args[] = {"sh", 0};
		sys_exec("/bin/sh", args);
		sys_exit(127);
	}
	sys_close(fds[0]);
	sys_write(fds[1], strlen(script), script);
	sys_close(fds[1]);
	sys_wait(&status);
}

/* 追加NREC条记录, 每条记录全是同一个字母, 最后是换行 */
static void append_records(char c)
{
	char rec[RECSIZE];
	for (int i = 0; i < RECSIZE - 1; i++)
		rec[i] = c;
	rec[RECSIZE - 1] = '\n';
	uint32 fd = sys_open("/t20/log", OPEN_WRITE | OPEN_APPEND);
	for (int i = 0; i < NREC; i++)
		sys_write(fd, RECSIZE, rec);
	sys_close(fd);
}

void main(int argc, char *argv[])
{
	static char block[PGSIZE];

	fprintf(STDOUT, "test_20: truncate and append on open\n");
	sys_mkdir("/t20");

	/* 1. 清空的是原来那个文件 */
	make_file("/t20/f", "hello world");
	sys_link("/t20/f", "/t20/g");
	uint32 inum = stat_of("/t20/f").inode_num;
	uint32 fd = sys_open("/t20/f", OPEN_WRITE | OPEN_TRUNC);
	check(fd != (uint32)-1 && stat_of("/t20/f").size == 0, "O_TRUNC empties the file");
	put(fd, "hi");
	sys_close(fd);
	file_stat_t st = stat_of("/t20/f");
	check(st.inode_num == inum && st.nlink == 2 && holds("/t20/g", "hi"),
		  "it is still the same file: the hard link sees the new content");

	/* 2. 大文件(用到索引块)清空后数据块全部归还 */
	uint32 before = free_blocks();
	fd = sys_open("/t20/big", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < 100; i++)
		sys_write(fd, sizeof(block), block);
	sys_close(fd);
	uint32 used = before - free_blocks();
	fd = sys_open("/t20/big", OPEN_WRITE | OPEN_TRUNC);
	sys_close(fd);
	check(used >= 101 && free_blocks() == before, "truncating a 400KB file returns all its blocks");

	/* 3. 不该清空的情况 */
	sys_close(sys_open("/t20/f", OPEN_READ | OPEN_TRUNC));
	check(holds("/t20/f", "hi"), "O_TRUNC is ignored without write access");
	fd = sys_open("/dev/null", OPEN_WRITE | OPEN_TRUNC | OPEN_APPEND);
	check(fd != (uint32)-1 && put(fd, "x") && stat_of("/dev/null").type == TYPE_DIVICE,
		  "both flags are harmless on a device");
	sys_close(fd);

	/* 4. 别的fd清空了文件, 原来位置靠后的fd接着写: 文件里没有空洞, 写到末尾 */
	make_file("/t20/s", "0123456789");
	uint32 a = sys_open("/t20/s", OPEN_WRITE);
	sys_lseek(a, 10, 0);
	sys_close(sys_open("/t20/s", OPEN_WRITE | OPEN_TRUNC));
	check(put(a, "tail") && holds("/t20/s", "tail"), "writing past a truncation still succeeds");
	sys_close(a);

	/* 5. 追加 */
	make_file("/t20/a", "start;");
	uint32 p = sys_open("/t20/a", OPEN_WRITE | OPEN_APPEND);
	uint32 q = sys_open("/t20/a", OPEN_WRITE | OPEN_APPEND);
	put(p, "p1;");
	put(q, "q1;");
	put(p, "p2;");
	check(holds("/t20/a", "start;p1;q1;p2;"), "two descriptors appending do not overwrite each other");
	sys_lseek(p, 0, 0);
	put(p, "p3;");
	check(holds("/t20/a", "start;p1;q1;p2;p3;"), "lseek does not move where an append goes");
	sys_close(p);
	sys_close(q);

	/* 6. 两个进程同时追加 */
	make_file("/t20/log", "");
	uint32 status;
	if (sys_fork() == 0) {
		append_records('A');
		sys_exit(0);
	}
	append_records('B');
	sys_wait(&status);
	int na = 0, nb = 0, torn = 0;
	char rec[RECSIZE];
	fd = sys_open("/t20/log", OPEN_READ);
	while (sys_read(fd, RECSIZE, rec) == RECSIZE) {
		for (int i = 1; i < RECSIZE - 1; i++)
			torn += rec[i] != rec[0];
		na += rec[0] == 'A';
		nb += rec[0] == 'B';
	}
	sys_close(fd);
	check(na == NREC && nb == NREC && torn == 0, "two processes append 200 records each, none lost");

	/* 7. shell的重定向 */
	make_file("/t20/r", "old content\n");
	sys_link("/t20/r", "/t20/r2");
	run_sh("echo new > /t20/r\n");
	check(holds("/t20/r2", "new\n"), "sh: > rewrites the file that the hard link names");
	run_sh("echo more >> /t20/r\n");
	check(holds("/t20/r2", "new\nmore\n"), "sh: >> appends");
	run_sh("echo gone > /dev/null\n");
	check(stat_of("/dev/null").type == TYPE_DIVICE, "sh: > /dev/null keeps the device");

	/* 8. cp: 覆盖目标的内容; 源和目标是同一个文件时什么都不能丢 */
	make_file("/t20/src", "data");
	make_file("/t20/dst", "something longer");
	sys_link("/t20/dst", "/t20/dst2");
	run_sh("cp /t20/src /t20/dst\n");
	check(holds("/t20/dst2", "data"), "cp overwrites in place");
	run_sh("cp /t20/src /t20/src\n");
	sys_link("/t20/src", "/t20/same");
	run_sh("cp /t20/src /t20/same\n");
	check(holds("/t20/src", "data"), "cp onto the same file does not destroy it");

	if (fails == 0)
		fprintf(STDOUT, "test_20: all checks passed\n");
	else
		fprintf(STDOUT, "test_20: %d checks failed\n", fails);
	sys_exit(fails != 0);
}
