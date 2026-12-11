/*
 * 来源: 本项目原创，拓展二的测试。GPL v2。
 */
/*
	测试七 (Astra拓展) 管道 / dup2 / getcwd
	1. 父子通过管道传数据, 写端全部关闭后读端得到EOF
	2. 传输量远大于管道缓冲区(4000字节), 验证读写阻塞与唤醒
	3. 读端全部关闭后写入失败 (不会永远阻塞)
	4. dup2重定向标准输出到管道; 管道上的fstat/lseek被拒绝
	5. getcwd与chdir配合
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

#define TOTAL 100000

void main(int argc, char *argv[])
{
	uint32 fds[2], status;
	char buf[256];

	/* 1. 基本传输与EOF */
	check(sys_pipe(fds) == 0, "pipe() succeeds");
	if (sys_fork() == 0) {
		sys_close(fds[0]);
		sys_write(fds[1], 5, "hello");
		sys_exit(0);                    // 退出时自动关闭写端
	}
	sys_close(fds[1]);
	check(sys_read(fds[0], sizeof(buf), buf) == 5 && strncmp(buf, "hello", 5) == 0, "read returns data written by child");
	check(sys_read(fds[0], sizeof(buf), buf) == 0, "read returns 0 (EOF) after all writers closed");
	sys_wait(&status);
	sys_close(fds[0]);

	/* 2. 大量数据: 校验和 */
	sys_pipe(fds);
	if (sys_fork() == 0) {
		sys_close(fds[0]);
		uint8 chunk[100];
		for (int sent = 0; sent < TOTAL; sent += 100) {
			for (int i = 0; i < 100; i++)
				chunk[i] = (uint8)(sent + i);
			if (sys_write(fds[1], 100, chunk) != 100)
				sys_exit(1);
		}
		sys_exit(0);
	}
	sys_close(fds[1]);
	int total = 0, bad = 0;
	uint32 n;
	uint8 rb[256];
	while ((n = sys_read(fds[0], sizeof(rb), rb)) > 0) {
		for (uint32 i = 0; i < n; i++)
			if (rb[i] != (uint8)(total + i))
				bad++;
		total += n;
	}
	sys_wait(&status);
	check(total == TOTAL && bad == 0 && status == 0, "100000 bytes cross a 4000-byte pipe intact (blocking read/write)");
	sys_close(fds[0]);

	/* 3. 没有读者的写入 */
	sys_pipe(fds);
	sys_close(fds[0]);
	check(sys_write(fds[1], 4, "data") != 4, "write with no reader does not block and reports short write");
	sys_close(fds[1]);

	/* 4. dup2重定向 */
	sys_pipe(fds);
	if (sys_fork() == 0) {
		sys_dup2(fds[1], STDOUT);
		sys_close(fds[0]);
		sys_close(fds[1]);
		fprintf(STDOUT, "redirected %d", 42);
		sys_exit(0);
	}
	sys_close(fds[1]);
	int got = 0;
	while ((n = sys_read(fds[0], sizeof(buf) - 1 - got, buf + got)) > 0)   // fprintf可能分多次write
		got += n;
	buf[got] = 0;
	sys_wait(&status);
	check(strcmp(buf, "redirected 42") == 0, "dup2 redirects child's stdout into the pipe");
	file_stat_t st;
	check(sys_fstat(fds[0], &st) == (uint32)-1, "fstat on a pipe is rejected");
	check(sys_dup2(fds[0], 99) == (uint32)-1, "dup2 with out-of-range fd fails");
	check(sys_dup2(77, 5) == (uint32)-1, "dup2 with closed fd fails");
	sys_close(fds[0]);

	/* 5. getcwd */
	sys_mkdir("/pdir");
	sys_chdir("/pdir");
	int len = sys_getcwd(buf, sizeof(buf));
	check(len == 5 && strcmp(buf, "/pdir") == 0, "getcwd returns /pdir after chdir");
	check(sys_getcwd(buf, 3) == -1, "getcwd with too small buffer fails");
	sys_chdir("/");
	sys_unlink("/pdir");

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
