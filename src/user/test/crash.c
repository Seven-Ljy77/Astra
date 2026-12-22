/*
 * 来源: 本项目原创，拓展九（断电实验）。GPL v2。
 */
/*
 * crash: 断电实验用的工作负载 (Astra 拓展九, 配合 scripts/crashtest.sh)
 *
 *   crash N      让内核在之后第 N+1 次写磁盘之前"断电" (内核需要用 CRASH=1 构建),
 *                然后执行一组固定的文件系统操作; N 足够大时不会断电, 最后输出总写盘次数
 *   crash check  重启之后检查: 每一组操作要么完整生效, 要么完全没有生效
 *
 * 操作分为 6 组, 每组在日志模式下是一个事务 (组之间调用 sync):
 *   1. 创建 /cr/a 并写入 20KB
 *   2. 创建目录 /cr/d, 在里面创建 /cr/d/b (8KB), 并建立硬链接 /cr/l -> /cr/a
 *   3. 删除 /cr/a (数据仍由 /cr/l 引用), 把 /cr/d/b 追加到 40KB (用到间接块)
 *   4. 创建 /cr/d/n (8KB, 另一种内容)
 *   5. rename /cr/d/n -> /cr/d/b, 替换掉原来的 40KB 文件 (改名、释放旧文件要一起生效)
 *   6. 删除 /cr/l 和 /cr/d/b、/cr/d
 * check 输出磁盘处于哪个完整状态, 或者报告"一半生效"。
 */
#include "help.h"

static char buf[40 * 1024];

static uint8 pat(uint32 i, uint32 seed) { return (uint8)((i * 13u + seed) & 0xFF); }

static int write_pat(char *path, uint32 from, uint32 len, uint32 seed)
{
	uint32 fd = sys_open(path, OPEN_CREATE | OPEN_WRITE);
	if (fd == (uint32)-1)
		return 0;
	sys_lseek(fd, from, LSEEK_SET);
	for (uint32 i = 0; i < len; i++)
		buf[i] = (char)pat(from + i, seed);
	uint32 n = sys_write(fd, len, buf);
	sys_close(fd);
	return n == len;
}

/* 文件不存在返回-1, 内容正确返回长度, 内容错误返回-2 */
static int file_state(char *path, uint32 seed)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return -1;
	uint32 n = sys_read(fd, sizeof(buf), buf);
	sys_close(fd);
	for (uint32 i = 0; i < n; i++)
		if ((uint8)buf[i] != pat(i, seed))
			return -2;
	return (int)n;
}

static int exists(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	sys_close(fd);
	return 1;
}

static void run(int n)
{
	if (sys_crash(n) < 0)
		fprintf(STDOUT, "crash: kernel built without CRASH=1, running without a crash point\n");
	fsstat_t s0, s1;
	sys_fsstat(&s0);

	sys_mkdir("/cr");
	write_pat("/cr/a", 0, 20 * 1024, 1);
	sys_sync();
	fprintf(STDOUT, "crash: group 1 done\n");

	sys_mkdir("/cr/d");
	write_pat("/cr/d/b", 0, 8 * 1024, 2);
	sys_link("/cr/a", "/cr/l");
	sys_sync();
	fprintf(STDOUT, "crash: group 2 done\n");

	sys_unlink("/cr/a");
	write_pat("/cr/d/b", 8 * 1024, 32 * 1024, 2);
	sys_sync();
	fprintf(STDOUT, "crash: group 3 done\n");

	write_pat("/cr/d/n", 0, 8 * 1024, 3);
	sys_sync();
	fprintf(STDOUT, "crash: group 4 done\n");

	sys_rename("/cr/d/n", "/cr/d/b");
	sys_sync();
	fprintf(STDOUT, "crash: group 5 done\n");

	sys_unlink("/cr/l");
	sys_unlink("/cr/d/b");
	sys_unlink("/cr/d");
	sys_sync();
	fprintf(STDOUT, "crash: group 6 done\n");

	sys_fsstat(&s1);
	fprintf(STDOUT, "crash: finished without crashing, %d disk writes\n", (int)(s1.disk_writes - s0.disk_writes));
}

/*
	判断磁盘处于哪个完整状态; 不属于任何一个就是"一半生效"
	状态 0: /cr 不存在, 或者只有空目录 /cr (第1组的 mkdir 之后, 或者第6组全部删除之后)
	状态 1~5: 第1~5组完成之后
*/
static void check(void)
{
	int a = file_state("/cr/a", 1), l = file_state("/cr/l", 1), b = file_state("/cr/d/b", 2);
	int n = file_state("/cr/d/n", 3), b3 = file_state("/cr/d/b", 3); // b3: b是否已经是改名过来的新内容
	int d = exists("/cr/d");
	int state = -1;
	if (a == -1 && l == -1 && !d && b == -1)
		state = 0;
	else if (a == 20 * 1024 && l == -1 && !d && b == -1)
		state = 1;
	else if (a == 20 * 1024 && l == 20 * 1024 && d && b == 8 * 1024 && n == -1)
		state = 2;
	else if (a == -1 && l == 20 * 1024 && d && b == 40 * 1024 && n == -1)
		state = 3;
	else if (a == -1 && l == 20 * 1024 && d && b == 40 * 1024 && n == 8 * 1024)
		state = 4;
	else if (a == -1 && l == 20 * 1024 && d && b3 == 8 * 1024 && n == -1)
		state = 5;
	if (state >= 0)
		fprintf(STDOUT, "crash-check: consistent, state %d\n", state);
	else
		fprintf(STDOUT, "crash-check: PARTIAL state (a=%d l=%d d=%d b=%d n=%d)\n", a, l, d, b, n);
}

void main(int argc, char *argv[])
{
	if (argc >= 2 && strcmp(argv[1], "check") == 0) {
		check();
		sys_exit(0);
	}
	int n = 1000000;
	if (argc >= 2)
		n = atoi(argv[1]);
	run(n);
	sys_exit(0);
}
