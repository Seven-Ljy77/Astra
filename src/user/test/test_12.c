/*
 * 来源: 本项目原创，拓展八的测试。GPL v2。
 */
/*
	测试十二 (Astra拓展) gcc的汇编器与ELF输出
	用/usr/bin/gcc汇编/test/gcctest下的汇编程序 (gcc -nostdlib x.s -o /t12), 再运行生成的程序, 检查输出和退出码:
	  - asm_hello.s    ecall输出一行
	  - asm_calc.s     函数调用、递归、栈、乘除法
	  - asm_data.s     .data/.bss/.rodata、各种宽度的数据、.equ、标签地址、64位li
	  - asm_rofault.s  向只读段写入, 进程被内核终止 (验证段权限)
	  - asm_bad.s      汇编错误: gcc报告文件名和行号并失败, 不生成输出文件
	指令编码的正确性另外在宿主机上与GNU as逐字节对比过 (见文档)
*/
#include "help.h"

#define OUT "/t12"
static int fails = 0;
static char out[4096];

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

/* 汇编一个/test/gcctest下的文件, 成功返回1 */
static int build(char *name)
{
	char path[64];
	strcpy(path, "/test/gcctest/");
	strcpy(path + strlen(path), name);
	char *argv[] = {"/usr/bin/gcc", "-nostdlib", path, "-o", OUT, NULL};
	sys_unlink(OUT);
	int st = run(argv);
	if (st != 0)
		fprintf(STDOUT, "gcc output:\n%s", out);
	return st == 0;
}

static int run_out(void)
{
	char *argv[] = {OUT, NULL};
	return run(argv);
}

void main(int argc, char *argv[])
{
	char *ver[] = {"/usr/bin/gcc", "--version", NULL};
	check(run(ver) == 0 && contains(out, "gcc (Astra)"), "gcc --version");

	check(build("asm_hello.s"), "assemble asm_hello.s");
	int st = run_out();
	check(st == 0 && strcmp(out, "hello from asm\n") == 0, "asm_hello prints 'hello from asm' and exits with 0");

	check(build("asm_calc.s"), "assemble asm_calc.s");
	check(run_out() == 0, "asm_calc: calls, recursion, stack, mul/div all correct");

	check(build("asm_data.s"), "assemble asm_data.s");
	st = run_out();
	if (st != 0)
		fprintf(STDOUT, "asm_data exit status %d (bit k set = check k+1 failed)\n", st);
	check(st == 0, "asm_data: sections, data widths, .equ, label addresses, 64-bit li");

	check(build("asm_rofault.s"), "assemble asm_rofault.s");
	check(run_out() == -1, "writing to .rodata kills the process (read-only text segment)");

	sys_unlink(OUT);
	char *bad[] = {"/usr/bin/gcc", "-nostdlib", "/test/gcctest/asm_bad.s", "-o", OUT, NULL};
	st = run(bad);
	fprintf(STDOUT, "%s", out);
	check(st == 1, "asm_bad.s: gcc fails with exit status 1");
	check(contains(out, "asm_bad.s:6:") && contains(out, "expected a memory operand"), "error message has file:line (bad memory operand)");
	check(contains(out, "asm_bad.s:7:") && contains(out, "unknown instruction 'foo'"), "error message has file:line (unknown instruction)");
	check(sys_open(OUT, OPEN_READ) == (uint32)-1, "no output file is written on error");

	sys_unlink(OUT);
	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
