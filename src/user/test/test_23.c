/*
 * 来源: 本项目原创，拓展十六的测试。GPL v2。
 */
/*
	测试二十三 (Astra拓展) Python解释器
	1. /test/pytest下的每个程序tNN_*.py: 输出必须与宿主机上的CPython 3.10给出的tNN_*.out逐字节相同
	   (包括未捕获异常时的调用栈); 同时给出运行耗时 (时钟滴答为0.1秒)
	2. 命令行: -V、-c、从标准输入读程序、命令行参数、退出码、打不开的文件
	3. 与系统的配合: 作为管道的一环、写文件、Ctrl-C (SIGINT)、内存用尽时得到MemoryError、退出后不泄漏内存
*/
#include "help.h"

#define PYTHON "/usr/bin/python"
#define MAX_TESTS 64

static int fails = 0;
static char out[16384];
static char ref[16384];

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 启动解释器: 标准输出和标准错误都写入管道; in_fd是标准输入 (-1表示不改) */
static int start(char **argv, int in_fd, uint32 *out_fd)
{
	uint32 fds[2];
	sys_pipe(fds);
	int pid = sys_fork();
	if (pid == 0) {
		if (in_fd >= 0)
			sys_dup2(in_fd, STDIN);
		sys_dup2(fds[1], STDOUT);
		sys_dup2(fds[1], STDERR);
		for (uint32 fd = 3; fd < N_OPEN_FILE_PER_PROC; fd++)
			sys_close(fd);
		sys_exec(PYTHON, argv);
		sys_exit(127);
	}
	sys_close(fds[1]);
	*out_fd = fds[0];
	return pid;
}

/* 读完输出并等待它退出, 返回退出码 */
static int finish(int pid, uint32 fd, char *buf, int size)
{
	uint32 n = 0, r;
	while (n < (uint32)size - 1 && (r = sys_read(fd, size - 1 - n, buf + n)) > 0 && r != (uint32)-1)
		n += r;
	buf[n] = '\0';
	sys_close(fd);
	uint32 st = 0;
	sys_waitpid(pid, &st, 0);
	return (int)st;
}

/* 运行解释器; input非NULL时作为标准输入 */
static int run(char **argv, char *input)
{
	uint32 in[2], fd;
	if (input) {
		sys_pipe(in);
		sys_write(in[1], strlen(input), input);
		sys_close(in[1]);
	}
	int pid = start(argv, input ? (int)in[0] : -1, &fd);
	if (input)
		sys_close(in[0]);
	return finish(pid, fd, out, sizeof(out));
}

static int run_code(char *code)
{
	char *argv[] = {"python", "-c", code, NULL};
	return run(argv, NULL);
}

static int read_file(char *path, char *buf, int size)
{
	uint32 fd = sys_open(path, OPEN_READ), n = 0, r;
	if (fd == (uint32)-1)
		return -1;
	while (n < (uint32)size - 1 && (r = sys_read(fd, size - 1 - n, buf + n)) > 0 && r != (uint32)-1)
		n += r;
	buf[n] = '\0';
	sys_close(fd);
	return (int)n;
}

/* 打印第一处不同所在的行 */
static void show_diff(void)
{
	int i = 0, line = 1, begin = 0;
	for (; out[i] && out[i] == ref[i]; i++)
		if (out[i] == '\n')
			line++, begin = i + 1;
	char *p[2] = {out + begin, ref + begin};
	for (int k = 0; k < 2; k++) {
		int n = 0;
		while (p[k][n] && p[k][n] != '\n' && n < 300)
			n++;
		p[k][n] = '\0';
	}
	fprintf(STDOUT, "line %d\n  astra:    %s\n  expected: %s\n", line, p[0], p[1]);
}

static void test_files(void)
{
	static dentry_t de[MAX_TESTS * 2 + 2];
	static char names[MAX_TESTS][MAXLEN_FILENAME];
	int n = 0;
	uint32 fd = sys_open("/test/pytest", OPEN_READ);
	uint32 len = sys_get_dentries(fd, de, sizeof(de));
	sys_close(fd);
	for (uint32 i = 0; i < len / sizeof(dentry_t); i++) {
		int l = strlen(de[i].name);
		if (l < 4 || strcmp(de[i].name + l - 3, ".py") != 0)
			continue;
		/* 按名字插入排序 */
		int j = n++;
		for (; j > 0 && strcmp(names[j - 1], de[i].name) > 0; j--)
			strcpy(names[j], names[j - 1]);
		strcpy(names[j], de[i].name);
	}
	check(n > 0, "found test programs in /test/pytest");
	for (int i = 0; i < n; i++) {
		char path[128], what[160];
		strcpy(path, "/test/pytest/");
		strcpy(path + strlen(path), names[i]);
		char *argv[] = {"python", path, NULL};
		uint64 t0 = sys_uptime();
		run(argv, NULL);
		uint64 t1 = sys_uptime();
		strcpy(path + strlen(path) - 3, ".out");
		int have = read_file(path, ref, sizeof(ref));
		int same = have >= 0 && strcmp(out, ref) == 0;
		if (!same)
			show_diff();
		strcpy(what, names[i]);
		strcpy(what + strlen(what), ": same output as CPython");
		check(same, what);
		fprintf(STDOUT, "       %d bytes of output, %d ticks\n", have, (int)(t1 - t0));
	}
}

static void test_command_line(void)
{
	char *v[] = {"python", "-V", NULL};
	check(run(v, NULL) == 0 && strncmp(out, "Python 3.10", 11) == 0, "python -V");
	check(run_code("print(2 ** 100, 0.1 + 0.2)") == 0 && strcmp(out, "1267650600228229401496703205376 0.30000000000000004\n") == 0,
	      "python -c");
	char *args[] = {"python", "-", "a", "b c", NULL};
	check(run(args, "import sys\nprint(sys.argv)\n") == 0 && strcmp(out, "['-', 'a', 'b c']\n") == 0,
	      "program from standard input, with arguments");
	check(run_code("import sys; sys.exit(7)") == 7, "sys.exit(7) sets the exit status");
	check(run_code("1 / 0") == 1, "uncaught exception: exit status 1");
	check(run_code("x = = 1") == 1 && strncmp(out, "  File \"<string>\", line 1\n", 26) == 0, "syntax error is reported");
	char *none[] = {"python", "/no/such.py", NULL};
	check(run(none, NULL) == 2, "missing file: exit status 2");
	char *in[] = {"python", "-c", "n = int(input())\nprint(sum(int(input()) for _ in range(n)))", NULL};
	check(run(in, "3\n10\n20\n12\n") == 0 && strcmp(out, "42\n") == 0, "input() reads standard input");
}

static void test_system(void)
{
	check(run_code("with open('/t23', 'w') as f:\n for i in range(2000): print(i, i * i, file=f)") == 0
	      && run_code("print(sum(int(l.split()[1]) for l in open('/t23')))") == 0 && strcmp(out, "2664667000\n") == 0,
	      "write a file, read it back in another process");
	sys_unlink("/t23");

	/* Ctrl-C: 死循环中收到SIGINT, 抛出可以捕获的KeyboardInterrupt */
	char *loop[] = {"python", "-c", "print('ready', flush=True)\ntry:\n while True: pass\nexcept KeyboardInterrupt: print('caught')", NULL};
	uint32 fd;
	int pid = start(loop, -1, &fd);
	sys_read(fd, 6, out);
	sys_kill(pid, SIGINT);
	check(finish(pid, fd, out, sizeof(out)) == 0 && strcmp(out, "caught\n") == 0, "SIGINT raises KeyboardInterrupt");

	/* 内存: 反复运行不泄漏; 用尽时抛出MemoryError, 而不是被内核终止 */
	check(run_code("a = []\ntry:\n while True: a.append([0] * 100000)\nexcept MemoryError: a = None; print('full')\nprint(len([1] * 100000))") == 0
	      && strcmp(out, "full\n100000\n") == 0, "out of memory raises MemoryError");
	if (strncmp(out, "full\n", 5) != 0)
		fprintf(STDOUT, "%s\n", out);
	memstat_t a, b;
	sys_memstat(&a);
	for (int i = 0; i < 5; i++)
		run_code("x = [str(i) for i in range(20000)]");
	sys_memstat(&b);
	fprintf(STDOUT, "free user pages: %d -> %d\n", a.free_user_pages, b.free_user_pages);
	check(a.free_user_pages <= b.free_user_pages + 8, "no memory leaked after the interpreter exits");
}

void main(int argc, char *argv[])
{
	test_files();
	test_command_line();
	test_system();
	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
