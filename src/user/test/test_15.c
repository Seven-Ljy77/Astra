/*
 * 来源: 本项目原创，拓展九的测试。GPL v2。
 */
/*
	测试十五 (Astra拓展九) 文件系统日志
	内核用 FSLOG=1 (默认) 构建时检查日志的行为; FSLOG=0 时只检查文件内容, 跳过日志相关的项。
	断电后的一致性不在这里测 (需要重启), 见 scripts/crashtest.sh 与宿主机上的 fsck。
*/
#include "help.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

static char buf[64 * 1024];
static char big[512 * 1024];

/* 文件第i个字节的内容: 让不同位置的内容各不相同, 便于发现写错位置 */
static uint8 pattern(uint32 i, uint32 seed)
{
	return (uint8)((i * 131u + seed * 7u + (i >> 12)) & 0xFF);
}

/* 检查文件内容: 长度为len, 内容为pattern(.., seed) */
static int verify(char *path, uint32 len, uint32 seed)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	uint32 off = 0;
	int ok = 1;
	while (ok) {
		uint32 n = sys_read(fd, sizeof(buf), buf);
		if (n == 0 || n == (uint32)-1)
			break;
		for (uint32 i = 0; i < n && ok; i++)
			ok = buf[i] == (char)pattern(off + i, seed);
		off += n;
	}
	sys_close(fd);
	return ok && off == len;
}

/* 以chunk字节为单位写一个len字节的文件 */
static int write_file(char *path, uint32 len, uint32 chunk, uint32 seed)
{
	uint32 fd = sys_open(path, OPEN_CREATE | OPEN_WRITE);
	if (fd == (uint32)-1)
		return 0;
	for (uint32 off = 0; off < len; off += chunk) {
		uint32 n = MIN(chunk, len - off);
		for (uint32 i = 0; i < n; i++)
			buf[i] = (char)pattern(off + i, seed);
		if (sys_write(fd, n, buf) != n) {
			sys_close(fd);
			return 0;
		}
	}
	sys_close(fd);
	return 1;
}

void main(int argc, char *argv[])
{
	fsstat_t s0, s1, s2;
	sys_fsstat(&s0);
	int logged = s0.log_enabled;
	fprintf(STDOUT, "log: %s, %d blocks\n", logged ? "enabled" : "disabled", s0.log_size);

	/* 1. 小写入: 1MB, 每次4KB。同一个位图块、inode块在一个事务里只写一次 */
	sys_sync();
	sys_fsstat(&s0);
	check(write_file("/log_a", 1 << 20, 4096, 1), "write 1MB in 4KB writes");
	sys_sync();
	sys_fsstat(&s1);
	check(verify("/log_a", 1 << 20, 1), "1MB file reads back correctly");
	if (logged) {
		check(s1.commits > s0.commits, "the writes were committed");
		check(s1.absorbed > s0.absorbed, "repeated writes to the same block were absorbed");
		/* 256个数据块 + 每个块都改inode和位图: 不合并的话要写3倍以上 */
		check(s1.disk_writes - s0.disk_writes < 3 * 256, "fewer than 3 disk writes per data block");
		check(s1.pending == 0, "nothing is pending after sync");
	}

	/* 2. 一次写入超过日志容量: 必须被拆成多个事务 */
	sys_fsstat(&s0);
	check(write_file("/log_b", sizeof(buf) * 8, sizeof(buf), 2), "write 512KB in 64KB writes");
	/* 一次write调用写512KB, 而日志里给数据的空间只有约340KB: 内核必须在一次调用内部拆成多个事务 */
	for (uint32 i = 0; i < sizeof(big); i++)
		big[i] = (char)pattern(i, 3);
	uint32 fd = sys_open("/log_c", OPEN_CREATE | OPEN_WRITE);
	uint32 total = sys_write(fd, sizeof(big), big);
	sys_close(fd);
	sys_sync();
	sys_fsstat(&s1);
	check(total == sizeof(big) && verify("/log_c", sizeof(big), 3), "one 512KB write call succeeds and reads back correctly");
	check(verify("/log_b", sizeof(buf) * 8, 2), "512KB file reads back correctly");
	if (logged)
		check(s1.commits - s0.commits >= 2, "large writes are split into several transactions");

	/* 3. 元数据操作: 建目录、建文件、硬链接、删除 */
	check(sys_mkdir("/logdir") == 0, "mkdir /logdir");
	char path[32] = "/logdir/f00";
	int made = 0;
	for (int i = 0; i < 40; i++) {
		path[9] = '0' + i / 10;
		path[10] = '0' + i % 10;
		made += write_file(path, 100 + i, 100 + i, i);
	}
	check(made == 40, "create 40 small files");
	check(sys_link("/logdir/f07", "/logdir/hard") == 0 && verify("/logdir/hard", 107, 7), "hard link reads the same data");
	int removed = 0;
	for (int i = 0; i < 40; i += 2) {
		path[9] = '0' + i / 10;
		path[10] = '0' + i % 10;
		removed += sys_unlink(path) == 0;
	}
	check(removed == 20, "unlink 20 of them");
	check(verify("/logdir/f39", 139, 39) && sys_open("/logdir/f38", OPEN_READ) == (uint32)-1, "the right files are left");

	/* 4. 两个进程同时写不同的文件 (两个核): 事务可以包含多个进程的操作 */
	int pid = sys_fork();
	if (pid == 0)
		sys_exit(write_file("/log_child", 300000, 1000, 5) ? 0 : 1);
	int mine = write_file("/log_parent", 300000, 1000, 6);
	uint32 st = 1;
	sys_wait(&st);
	sys_sync();
	check(mine && st == 0, "two processes write at the same time");
	check(verify("/log_child", 300000, 5) && verify("/log_parent", 300000, 6), "both files read back correctly");

	/* 5. 删除大文件: 释放的块分布在多个位图块里也不会撑爆日志 */
	statfs_t f0, f1;
	sys_statfs(&f0);
	sys_unlink("/log_a");
	sys_unlink("/log_b");
	sys_unlink("/log_c");
	sys_unlink("/log_child");
	sys_unlink("/log_parent");
	for (int i = 1; i < 40; i += 2) {
		path[9] = '0' + i / 10;
		path[10] = '0' + i % 10;
		sys_unlink(path);
	}
	sys_unlink("/logdir/hard");
	sys_unlink("/logdir");
	sys_sync();
	sys_statfs(&f1);
	check(f1.free_blocks > f0.free_blocks, "deleting the files returns their blocks");

	sys_fsstat(&s2);
	fprintf(STDOUT, "disk reads %d, disk writes %d, commits %d, log writes %d, absorbed %d\n",
		(int)s2.disk_reads, (int)s2.disk_writes, (int)s2.commits, (int)s2.log_writes, (int)s2.absorbed);
	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
