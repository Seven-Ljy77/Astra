/*
 * 来源: 本项目原创，拓展八的测试。GPL v2。
 */
/*
	测试十四 (Astra拓展) gcc与真正的GCC对比
	/home/demo下的每个示例程序有两个版本:
	  - 在Astra里用/usr/bin/gcc编译 (本测试当场编译)
	  - 在宿主机上用riscv64-linux-gnu-gcc -O1编译的参照版本 /test/ref/<名字>.ref (同样的libc.c、crt0.s和头文件, 见mk/user.mk)
	用相同的参数和标准输入运行两个版本, 要求退出码和全部输出完全相同;
	同时给出编译耗时、两个版本的文件大小和运行耗时 (时钟滴答为0.1秒) 作为参考;
	bench.c是计算密集型的基准, 它输出的各项耗时不参与比较
*/
#include "help.h"

#define OUT "/t14"
static int fails = 0;
static char out[8192];
static char ref_out[8192];

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 运行path处的程序: input非NULL时作为标准输入; 输出收集到buf里, 返回退出码 */
static int run(char *path, char **argv, char *input, char *buf, int size)
{
	uint32 fds[2], in[2];
	sys_pipe(fds);
	if (input)
		sys_pipe(in);
	int pid = sys_fork();
	if (pid == 0) {
		if (input) {
			sys_dup2(in[0], STDIN);
			sys_close(in[0]);
			sys_close(in[1]);
		}
		sys_dup2(fds[1], STDOUT);
		sys_dup2(fds[1], STDERR);
		sys_close(fds[0]);
		sys_close(fds[1]);
		sys_exec(path, argv);
		sys_exit(127);
	}
	if (input) {
		sys_close(in[0]);
		sys_write(in[1], strlen(input), input);
		sys_close(in[1]);
	}
	sys_close(fds[1]);
	uint32 n = 0, r;
	while (n < (uint32)size - 1 && (r = sys_read(fds[0], size - 1 - n, buf + n)) > 0 && r != (uint32)-1)
		n += r;
	buf[n] = '\0';
	sys_close(fds[0]);
	uint32 st = 0;
	sys_waitpid(pid, &st, 0);
	return (int)st;
}

static uint32 file_size(char *path)
{
	uint32 fd = sys_open(path, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	file_stat_t st;
	sys_fstat(fd, &st);
	sys_close(fd);
	return st.size;
}

/* 打印输出的前几行, 让人能看到程序在做什么 */
static void show_head(char *s, int lines)
{
	for (; *s && lines > 0; s++) {
		if (*s == '\n')
			lines--;
		fprintf(STDOUT, "%c", *s);
	}
	if (*s)
		fprintf(STDOUT, "    ...\n");
}

/* "(N ticks)" 形式的耗时 */
static int is_time(char *s)
{
	if (*s++ != '(')
		return 0;
	while (*s >= '0' && *s <= '9')
		s++;
	return strncmp(s, " ticks)", 7) == 0;
}

/* 比较两份输出; 括号里的耗时 "(N ticks)" 和 "total N ticks" 两个版本自然不同, 比较时跳过 */
static int same_output(char *a, char *b)
{
	while (*a && *b) {
		if (is_time(a) || strncmp(a, "total ", 6) == 0) {
			if (*b != *a)
				return 0;
			while (*a && *a != '\n')
				a++;
			while (*b && *b != '\n')
				b++;
			continue;
		}
		if (*a++ != *b++)
			return 0;
	}
	return *a == *b;
}

static void compare_lib(char *name, char *lib, char *arg, char *input)
{
	char src[64], ref[64], what[128];
	strcpy(src, "/home/demo/");
	strcpy(src + strlen(src), name);
	strcpy(ref, "/test/ref/");
	strcpy(ref + strlen(ref), name);
	strcpy(src + strlen(src), ".c");
	strcpy(ref + strlen(ref), ".ref");

	fprintf(STDOUT, "---- %s\n", src);
	sys_unlink(OUT);
	char *cc[] = {"/usr/bin/gcc", src, "-o", OUT, lib, NULL};
	uint64 t0 = sys_uptime();
	int st = run(cc[0], cc, NULL, out, sizeof(out));
	uint64 t1 = sys_uptime();
	strcpy(what, "compile ");
	strcpy(what + 8, src);
	if (st != 0)
		fprintf(STDOUT, "%s", out);
	check(st == 0, what);
	if (st != 0)
		return;

	/* 两个版本的argv[0]相同 (都是程序名), 输出才能逐字节比较 */
	char *args[] = {name, arg, NULL};
	uint64 t2 = sys_uptime();
	int st1 = run(OUT, args, input, out, sizeof(out));
	uint64 t3 = sys_uptime();
	int st2 = run(ref, args, input, ref_out, sizeof(ref_out));
	uint64 t4 = sys_uptime();
	show_head(out, 6);
	fprintf(STDOUT, "compile %d ticks; size astra %d / gcc %d bytes; run astra %d / gcc %d ticks\n",
		(int)(t1 - t0), file_size(OUT), file_size(ref), (int)(t3 - t2), (int)(t4 - t3));
	int same = st1 == st2 && same_output(out, ref_out);
	if (!same)
		fprintf(STDOUT, "exit %d vs %d\n=== astra:\n%s=== gcc:\n%s===\n", st1, st2, out, ref_out);
	strcpy(what, name);
	strcpy(what + strlen(what), ": same output and exit status as GCC build");
	check(same, what);
}

static void compare(char *name, char *arg, char *input)
{
	compare_lib(name, NULL, arg, input);
}

void main(int argc, char *argv[])
{
	compare("hello", "world", NULL);
	compare("sort", "3000", NULL);
	compare("files", NULL, NULL);
	compare("pipe", "200", NULL);
	compare("signal", NULL, NULL);
	compare("calc", NULL, "1+2*3\nx = (4 - 6) * -5\nx % 3 + x / 3\ny = x * x - 1\n7/0\n2 +\n(1\nquit\n");
	compare("life", "12", NULL);
	compare("wordfreq", "/home/demo/wordfreq.c", NULL);
	compare("mandel", "23", NULL);
	compare_lib("orbit", "-lm", "3", NULL);
	compare("bench", "20", NULL);

	sys_unlink(OUT);
	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
