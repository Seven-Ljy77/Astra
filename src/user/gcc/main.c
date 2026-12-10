/*
 * main.c: gcc的驱动程序 —— 解析命令行, 把各个输入文件交给相应的阶段, 最后写出可执行文件
 *
 * 用法: gcc [选项] 文件...
 *   文件         .s 汇编源文件
 *   -o 文件      输出文件名 (默认 a.out)
 *   -nostdlib    不加入 /lib/crt0.s (此时程序自己提供 _start 或 main)
 *   -v           显示每个阶段及耗时
 *   --sysroot=D  头文件和库的位置 (默认是根目录: /include、/lib; 宿主机版测试时用)
 *   --version    显示版本
 */
#include "gcc.h"

static char *sysroot = "";
static char *output = "a.out";
static bool opt_nostdlib;

static Vec inputs;   // 输入文件名

static void usage(int code)
{
	(code ? eprintf : oprintf)(
		"usage: gcc [options] file...\n"
		"  -o <file>      write the executable to <file> (default a.out)\n"
		"  -nostdlib      do not link /lib/crt0.s\n"
		"  -v             show each stage and its time\n"
		"  --version      show version\n");
	os_exit(code);
}

static char *lib_path(const char *name)
{
	return format("%s/lib/%s", sysroot, name);
}

static void parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		char *a = argv[i];
		if (seq(a, "-o")) {
			if (++i >= argc)
				fatal("missing filename after '-o'");
			output = argv[i];
		} else if (starts_with(a, "-o") && a[2]) {
			output = a + 2;
		} else if (seq(a, "-nostdlib")) {
			opt_nostdlib = true;
		} else if (seq(a, "-v")) {
			opt_verbose = true;
		} else if (starts_with(a, "--sysroot=")) {
			sysroot = a + 10;
		} else if (seq(a, "--version")) {
			oprintf("gcc (Astra) %s\n", GCC_VERSION);
			os_exit(0);
		} else if (seq(a, "--help") || seq(a, "-h")) {
			usage(0);
		} else if (a[0] == '-' && a[1]) {
			fatal("unrecognized option '%s'", a);
		} else {
			vec_push(&inputs, a);
		}
	}
	if (inputs.len == 0)
		fatal("no input files");
}

static AsmInput *asm_inputs;
static int nasm;

static void add_asm(char *name, char *text)
{
	asm_inputs[nasm].name = name;
	asm_inputs[nasm].text = text;
	nasm++;
}

static char *read_or_die(const char *path)
{
	size_t len;
	char *p = os_read_file(path, &len);
	if (!p)
		fatal("%s: No such file or directory", path);
	return p;
}

int main(int argc, char **argv)
{
	parse_args(argc, argv);
	asm_inputs = xalloc(sizeof(AsmInput) * (inputs.len + 4));
	uint64_t t0 = os_ticks();

	if (!opt_nostdlib)
		add_asm(lib_path("crt0.s"), read_or_die(lib_path("crt0.s")));
	for (int i = 0; i < inputs.len; i++) {
		char *path = inputs.data[i];
		if (ends_with(path, ".s") || ends_with(path, ".S"))
			add_asm(path, read_or_die(path));
		else
			fatal("%s: unsupported file type", path);
	}

	AsmImage img;
	if (!assemble(asm_inputs, nasm, &img))
		os_exit(1);
	uint64_t t1 = os_ticks();
	Buf elf = elf_write(&img);
	if (!os_write_file(output, elf.data, elf.len))
		fatal("cannot write %s", output);
	if (opt_verbose)
		eprintf("gcc: assemble %d file(s): text %d bytes, data %d bytes, bss %d bytes (%d ms)\n"
			"gcc: wrote %s (%d bytes)\n",
			nasm, (int)img.text.len, (int)img.data.len, (int)img.bss_size, (int)(t1 - t0),
			output, (int)elf.len);
	os_exit(0);   /* Astra的用户程序不能从main返回 (没有crt0), 必须显式退出 */
}
