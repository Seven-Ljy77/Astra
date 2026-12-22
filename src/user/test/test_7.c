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

/* 用管道把脚本交给 /bin/sh 执行, 返回shell的退出码 */
static int run_sh(char *script)
{
	uint32 fds[2], status = 1;
	sys_pipe(fds);
	if (sys_fork() == 0) {
		sys_dup2(fds[0], STDIN);
		sys_close(fds[0]);
		sys_close(fds[1]);
		/* 提示符和回显不是要检查的内容 */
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
	return (int)status;
}

/* 文件存在则删除它并返回1 (命令是否执行过, 由它创建的文件判断) */
static int created(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	sys_close(fd);
	sys_unlink(path);
	return 1;
}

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

	/* 6. shell的 && : 前一条成功(退出码0)才执行后一条 */
	int sh_status = run_sh("echo a > /sh_a && echo b > /sh_b && echo c > /sh_c\n"
			"cat /no_such && echo x > /sh_d\n"
			"no_such_cmd && echo x > /sh_e\n"
			"cd /no_such && echo x > /sh_f\n"
			"echo ok | grep ok && echo y > /sh_g\n"
			"echo no | grep zzz && echo y > /sh_h\n"
			"echo 1 > /sh_i && cat /no_such && echo 2 > /sh_j\n"
			"mkdir /sh_dir && cd /sh_dir&&echo z > rel\n"
			"cd /\n");
	check(sh_status == 0, "shell runs the script and exits");
	int a = created("/sh_a"), b = created("/sh_b"), c = created("/sh_c");
	check(a && b && c, "a && b && c runs all three when they succeed");
	int d = created("/sh_d"), e = created("/sh_e"), f = created("/sh_f");
	check(!d && !e && !f, "&& skips after a failed command, unknown command or failed cd");
	int g = created("/sh_g"), h = created("/sh_h");
	check(g && !h, "&& uses the status of the last stage of a pipeline");
	int i = created("/sh_i"), j = created("/sh_j");
	check(i && !j, "&& stops at the first failure in the middle of a chain");
	check(created("/sh_dir/rel"), "cd before && affects the next command (no spaces needed)");
	sys_unlink("/sh_dir");

	/* 不带参数的cd回到用户的工作区/home */
	run_sh("cd /dev && cd && echo x > sh_home\n");
	check(created("/home/sh_home"), "cd without arguments goes to /home");

	/* 语法错误时整行都不执行 */
	run_sh("echo x > /sh_k &&\n"
	       "&& echo x > /sh_l\n"
	       "echo x > /sh_m && && echo x > /sh_n\n"
	       "echo x > /sh_o && echo x > /sh_p &\n"
	       "echo x > /sh_q &&& echo x > /sh_r\n"
	       "echo after > /sh_s\n");
	int ran = created("/sh_k") + created("/sh_l") + created("/sh_m") + created("/sh_n") +
		  created("/sh_o") + created("/sh_p") + created("/sh_q") + created("/sh_r");
	check(ran == 0, "a line with a && syntax error runs nothing");
	check(created("/sh_s"), "the shell keeps reading after a syntax error");

	/* 引号与反斜杠; 运算符两边不写空格 */
	run_sh("echo 'a  b|c>d && e' \"x 'y' \\\" \\\\\" p\\ q ''z>/sh_t\n"
	       "echo one two|wc>/sh_u\n"
	       "echo 'x > /sh_v\n");
	uint32 fd = sys_open("/sh_t", OPEN_READ);
	len = (int)sys_read(fd, sizeof(buf) - 1, buf);
	buf[len > 0 ? len : 0] = '\0';
	sys_close(fd);
	check(strcmp(buf, "a  b|c>d && e x 'y' \" \\ p q z\n") == 0, "quotes and backslashes keep special characters");
	fd = sys_open("/sh_u", OPEN_READ);
	len = (int)sys_read(fd, sizeof(buf) - 1, buf);
	sys_close(fd);
	check(len > 0 && strncmp(buf, "one", 3) != 0, "a|b>c works without spaces");
	check(!created("/sh_v"), "an unterminated quote is a syntax error");
	sys_unlink("/sh_t");
	sys_unlink("/sh_u");

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
