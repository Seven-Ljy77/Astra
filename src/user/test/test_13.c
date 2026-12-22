/*
 * 来源: 本项目原创，拓展八的测试。GPL v2。
 */
/*
	测试十三 (Astra拓展) gcc的C编译器
	在Astra里用/usr/bin/gcc编译/test/gcctest下的C程序, 运行生成的程序并检查结果:
	  - c_*.c       自检程序: 每个程序用CHECK逐项比较表达式的值与预期值 (预期值事先用宿主机的原生gcc验证过),
	                全部正确时输出 "PASS <文件名> (<n> checks)", 退出码为失败的项数
	                覆盖整数运算与类型转换、指针与数组、结构体/联合/枚举、控制流、函数与可变参数、
	                预处理器、初始化器、libc (printf/字符串/malloc/sscanf/qsort...) 等
	                c_float.c、c_floatio.c、c_math.c 是浮点数: 语言、输入输出、数学库 (最后一个要加 -lm)
	  - abi_c.c + abi_s.s   与手写的汇编函数互相调用, 检查调用约定
	  - multi_a.c + multi_b.c   多个源文件组成一个程序 (extern、同名static互不影响)
	  - err_*.c     编译错误: gcc给出 文件名:行号 和错误信息, 退出码为1, 不生成输出文件
	  - -S / -E     只生成汇编 / 只做预处理
*/
#include "help.h"

#define OUT "/t13"
static int fails = 0;
static char out[8192];

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* 运行程序, 把标准输出和标准错误收集到out里, 返回退出码 */
static int run(char **argv)
{
	uint32 fds[2];
	sys_pipe(fds);
	int pid = sys_fork();
	if (pid == 0) {
		sys_dup2(fds[1], STDOUT);
		sys_dup2(fds[1], STDERR);
		sys_close(fds[0]);
		sys_close(fds[1]);
		sys_exec(argv[0], argv);
		sys_exit(127);
	}
	sys_close(fds[1]);
	uint32 n = 0, r;
	while (n < sizeof(out) - 1 && (r = sys_read(fds[0], sizeof(out) - 1 - n, out + n)) > 0 && r != (uint32)-1)
		n += r;
	out[n] = '\0';
	sys_close(fds[0]);
	uint32 st = 0;
	sys_waitpid(pid, &st, 0);
	return (int)st;
}

static int contains(char *s, char *sub)
{
	int m = strlen(sub);
	for (; *s; s++)
		if (strncmp(s, sub, m) == 0)
			return 1;
	return 0;
}

static char *path_of(char *buf, char *name)
{
	strcpy(buf, "/test/gcctest/");
	strcpy(buf + strlen(buf), name);
	return buf;
}

/* 编译并运行一个自检程序 (name2非NULL时两个文件一起编译, 也可以是 -lm) */
static void self_check(char *name, char *name2)
{
	char p1[64], p2[64], what[128];
	char *argv[] = {"/usr/bin/gcc", path_of(p1, name), "-o", OUT, NULL, NULL, NULL};
	if (name2) {
		argv[2] = name2[0] == '-' ? name2 : path_of(p2, name2);
		argv[3] = "-o";
		argv[4] = OUT;
	}
	sys_unlink(OUT);
	int st = run(argv);
	strcpy(what, "compile ");
	strcpy(what + 8, name);
	if (st != 0)
		fprintf(STDOUT, "%s", out);
	check(st == 0, what);
	if (st != 0)
		return;
	char *prog[] = {OUT, NULL};
	st = run(prog);
	fprintf(STDOUT, "%s", out);
	strcpy(what, "run ");
	strcpy(what + 4, name);
	strcpy(what + 4 + strlen(name), ": all checks pass");
	check(st == 0 && contains(out, "PASS "), what);
}

/* 编译一个有错误的程序, 检查错误信息 */
static void expect_error(char *name, char *where, char *msg)
{
	char p[64], what[160];
	char *argv[] = {"/usr/bin/gcc", path_of(p, name), "-o", OUT, NULL};
	sys_unlink(OUT);
	int st = run(argv);
	fprintf(STDOUT, "%s", out);
	strcpy(what, name);
	strcpy(what + strlen(what), ": error reported at ");
	strcpy(what + strlen(what), where);
	check(st == 1 && contains(out, where) && contains(out, msg) && sys_open(OUT, OPEN_READ) == (uint32)-1, what);
}

void main(int argc, char *argv[])
{
	self_check("c_arith.c", NULL);
	self_check("c_ptr.c", NULL);
	self_check("c_struct.c", NULL);
	self_check("c_control.c", NULL);
	self_check("c_func.c", NULL);
	self_check("c_pp.c", NULL);
	self_check("c_init.c", NULL);
	self_check("c_misc.c", NULL);
	self_check("c_libc.c", NULL);
	self_check("c_float.c", NULL);
	self_check("c_floatio.c", NULL);
	self_check("c_math.c", "-lm");
	self_check("abi_c.c", "abi_s.s");
	self_check("multi_a.c", "multi_b.c");

	expect_error("err_undecl.c", "err_undecl.c:5:13:", "'bogus' undeclared");
	expect_error("err_syntax.c", "err_syntax.c:5:2:", "expected ',' or ';' before 'return'");
	expect_error("err_implicit.c", "err_implicit.c:4:2:", "implicit declaration of function 'printf'");
	expect_error("err_link.c", "err_link.c:6:", "undefined reference to 'helper'");
	expect_error("err_longdouble.c", "err_longdouble.c:4:7:", "'long double' is not supported");
	expect_error("err_fmod.c", "err_fmod.c:5:11:", "invalid operands to '%' (have 'double' and 'int')");
	expect_error("err_nolm.c", "err_nolm.c:6:", "undefined reference to 'sin'");

	/* -S: 只生成汇编文件; -E: 预处理结果输出到标准输出 */
	sys_unlink("/c_pp.s");
	char *s_argv[] = {"/usr/bin/gcc", "-S", "/test/gcctest/c_pp.c", "-o", "/c_pp.s", NULL};
	int st = run(s_argv);
	uint32 fd = sys_open("/c_pp.s", OPEN_READ);
	int n = 0;
	if (fd != (uint32)-1) {
		n = sys_read(fd, sizeof(out) - 1, out);
		out[n > 0 ? n : 0] = '\0';
		sys_close(fd);
	}
	check(st == 0 && fd != (uint32)-1 && contains(out, "main:") && contains(out, "call check_"), "gcc -S writes assembly (main: ... call check_)");
	sys_unlink("/c_pp.s");
	char *e_argv[] = {"/usr/bin/gcc", "-E", "/test/gcctest/c_pp.c", NULL};
	st = run(e_argv);
	check(st == 0 && contains(out, "check_((long)(((3 + 1) * (3 + 1)))"), "gcc -E expands macros");

	sys_unlink(OUT);
	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
