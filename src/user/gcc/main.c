/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * main.c: gcc的驱动程序 —— 解析命令行, 把各个输入文件交给相应的阶段, 最后写出可执行文件
 *
 * 用法: gcc [选项] 文件...
 *   文件          .c C源文件, .s 汇编源文件 (可以混合, 多个文件组成一个程序)
 *   -o 文件       输出文件名 (默认 a.out)
 *   -S            只编译成汇编: 每个 x.c 生成 x.s (不汇编)
 *   -E            只做预处理, 结果输出到标准输出
 *   -I 目录       增加头文件搜索目录
 *   -D 名字[=值]  定义宏;  -U 名字  取消宏
 *   -lm           一起编译数学库 /usr/lib/libm.c (sin、pow等, 声明在math.h)
 *   -nostdlib     不加入 /usr/lib/crt0.s 和 /usr/lib/libc.c (程序自己提供 _start 或 main)
 *   -v            显示每个阶段及耗时
 *   --sysroot=D   头文件和库的位置 (默认是根目录: /usr/include、/usr/lib; 宿主机版测试时用)
 *   --version     显示版本
 *   -O* -W* -g -std=* -c 之外的常见选项会被接受并忽略, 方便直接套用习惯的命令行
 *
 * 一次调用完成全部工作: 每个.c文件分别 预处理→语法分析→代码生成 得到汇编文本,
 * 再与 /usr/lib/crt0.s、libc 的汇编文本以及用户的.s文件一起交给汇编器, 生成ELF
 */
#include "gcc.h"

static char *sysroot = "";
static char *output = NULL;
static bool opt_S, opt_E, opt_nostdlib, opt_libm;

static Vec inputs;     // 输入文件名
static Vec defines;    // -D / -U, 按顺序: "D name=value" / "U name"
static Vec incdirs;    // -I

static void usage(int code)
{
	(code ? eprintf : oprintf)(
		"usage: gcc [options] file...\n"
		"  file           C source (.c) or assembly (.s); several files form one program\n"
		"  -o <file>      write the output to <file> (default a.out)\n"
		"  -S             compile only; write assembly x.s for each x.c\n"
		"  -E             preprocess only; write to standard output\n"
		"  -I <dir>       add a directory to the include search path\n"
		"  -D <name>[=v]  define a macro;  -U <name>  undefine a macro\n"
		"  -lm            add the math library /usr/lib/libm.c\n"
		"  -nostdlib      do not link /usr/lib/crt0.s and /usr/lib/libc.c\n"
		"  -v             show each stage and its time\n"
		"  --version      show version\n");
	os_exit(code);
}

static char *take_arg(int argc, char **argv, int *i, const char *opt)
{
	char *a = argv[*i];
	if (a[slen(opt)])
		return a + slen(opt);
	if (++*i >= argc)
		fatal("missing argument after '%s'", opt);
	return argv[*i];
}

static void parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		char *a = argv[i];
		if (starts_with(a, "-o")) {
			output = take_arg(argc, argv, &i, "-o");
		} else if (seq(a, "-S")) {
			opt_S = true;
		} else if (seq(a, "-E")) {
			opt_E = true;
		} else if (starts_with(a, "-I")) {
			vec_push(&incdirs, take_arg(argc, argv, &i, "-I"));
		} else if (starts_with(a, "-D")) {
			vec_push(&defines, format("D%s", take_arg(argc, argv, &i, "-D")));
		} else if (starts_with(a, "-U")) {
			vec_push(&defines, format("U%s", take_arg(argc, argv, &i, "-U")));
		} else if (seq(a, "-nostdlib")) {
			opt_nostdlib = true;
		} else if (starts_with(a, "-l")) {
			char *lib = take_arg(argc, argv, &i, "-l");
			if (seq(lib, "m"))
				opt_libm = true;
			else if (!seq(lib, "c"))   /* libc总是会加入 */
				fatal("cannot find -l%s (only -lm is available)", lib);
		} else if (seq(a, "-v")) {
			opt_verbose = true;
		} else if (starts_with(a, "--sysroot=")) {
			sysroot = a + 10;
		} else if (seq(a, "--version")) {
			oprintf("gcc (Astra) %s\n", GCC_VERSION);
			os_exit(0);
		} else if (seq(a, "--help") || seq(a, "-h")) {
			usage(0);
		} else if (seq(a, "-c")) {
			fatal("-c is not supported: Astra gcc builds a whole program in one step "
			      "(list all .c/.s files on one command line)");
		} else if (starts_with(a, "-O") || starts_with(a, "-W") || seq(a, "-g") || starts_with(a, "-std=") ||
			   starts_with(a, "-f") || starts_with(a, "-m") || seq(a, "-pedantic") || seq(a, "-w")) {
			/* 常见的优化/警告选项: 接受并忽略 */
		} else if (a[0] == '-' && a[1]) {
			fatal("unrecognized option '%s'", a);
		} else {
			vec_push(&inputs, a);
		}
	}
	if (inputs.len == 0)
		fatal("no input files");
	if (output && (opt_S || opt_E) && inputs.len > 1)
		fatal("cannot specify '-o' with '-S' or '-E' and multiple files");
}

static char *read_or_die(const char *path)
{
	size_t len;
	char *p = os_read_file(path, &len);
	if (!p)
		fatal("%s: No such file or directory", path);
	return p;
}

/* 每个编译单元开始前: 重置预处理器, 设置搜索路径和 -D/-U */
static void setup_cpp(void)
{
	cpp_init();
	for (int i = 0; i < defines.len; i++) {
		char *d = defines.data[i];
		if (d[0] == 'U') {
			cpp_undef(d + 1);
			continue;
		}
		char *eq = schr(d + 1, '=');
		if (eq)
			cpp_define(xstrndup(d + 1, eq - d - 1), eq + 1);
		else
			cpp_define(d + 1, "1");
	}
}

static bool include_paths_ready;

static void setup_include_paths(void)
{
	if (include_paths_ready)
		return;
	include_paths_ready = true;
	for (int i = 0; i < incdirs.len; i++)
		cpp_add_include_path(incdirs.data[i]);
	cpp_add_include_path(format("%s/usr/include", sysroot));
}

/* -E: 把token重新拼成源码; 宏展开得到的token按宏调用所在的源码行归行 */
static void print_tokens(Token *tok)
{
	Buf b = {0};
	File *last_file = NULL;
	int last_line = 0;
	for (; tok->kind != TK_EOF; tok = tok->next) {
		Token *root = tok;
		while (root->origin)
			root = root->origin;
		if (root->file != last_file || root->line_no != last_line) {
			if (last_file)
				buf_putc(&b, '\n');
			last_file = root->file;
			last_line = root->line_no;
		} else if (tok->has_space) {
			buf_putc(&b, ' ');
		}
		buf_write(&b, tok->loc, tok->len);
	}
	buf_putc(&b, '\n');
	os_write(1, b.data, b.len);
}

static int tu_count;

/* 编译一个C文件, 返回生成的汇编块 (-E时返回NULL) */
static Chunk *compile_c(const char *path)
{
	uint64_t t0 = os_ticks();
	setup_include_paths();
	setup_cpp();
	Token *tok = tokenize_file(path);
	if (!tok)
		fatal("%s: No such file or directory", path);
	tok = preprocess(tok);
	uint64_t t1 = os_ticks();
	if (opt_E) {
		print_tokens(tok);
		return NULL;
	}
	File *file = tok->file;
	/* 第一个token可能来自头文件: 找到这个.c文件本身对应的File */
	File **files = get_input_files();
	for (int i = 0; i < file_count(); i++)
		if (seq(files[i]->name, path))
			file = files[i];
	Obj *prog = parse(tok, tu_count++);
	uint64_t t2 = os_ticks();
	Chunk *chunks = codegen(prog, file);
	uint64_t t3 = os_ticks();
	if (opt_verbose)
		eprintf("gcc: %s: preprocess %d ms, parse %d ms, codegen %d ms\n",
			path, (int)(t1 - t0), (int)(t2 - t1), (int)(t3 - t2));
	return chunks;
}

/* 文本里出现的所有标识符 (汇编文件里引用的符号都算作"用到了") */
static void scan_identifiers(char *s, Vec *out)
{
	while (*s) {
		if (*s == '#') {   /* 注释 */
			while (*s && *s != '\n')
				s++;
			continue;
		}
		if (*s == '_' || *s == '.' || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) {
			char *start = s;
			while (*s == '_' || *s == '.' || *s == '$' || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
			       (*s >= '0' && *s <= '9'))
				s++;
			vec_push(out, xstrndup(start, s - start));
			continue;
		}
		s++;
	}
}

/*
	去掉用不到的函数和变量: 从main和汇编文件引用的符号出发, 沿着"块引用了哪些符号"做可达性分析,
	没有被访问到的块不交给汇编器
*/
static void mark_reachable(Chunk **tus, int ntu, AsmInput *asm_inputs, int nasm)
{
	HashMap defs = {0};
	int total = 0, kept = 0;
	for (int i = 0; i < ntu; i++)
		for (Chunk *c = tus[i]; c; c = c->next)
			if (c->label) {
				hashmap_put(&defs, c->label, c);
				total++;
			}
	Vec work = {0};
	vec_push(&work, "main");
	vec_push(&work, "_start");
	for (int i = 0; i < nasm; i++)
		scan_identifiers(asm_inputs[i].text, &work);
	while (work.len > 0) {
		char *name = work.data[--work.len];
		Chunk *c = hashmap_get(&defs, name);
		if (!c || c->keep)
			continue;
		c->keep = true;
		kept++;
		for (int i = 0; i < c->refs.len; i++)
			vec_push(&work, c->refs.data[i]);
	}
	if (opt_verbose)
		eprintf("gcc: kept %d of %d functions and variables (the rest are unused)\n", kept, total);
}

/* foo/bar.c -> bar.s */
static char *asm_name(const char *path)
{
	const char *base = srchr(path, '/') ? srchr(path, '/') + 1 : path;
	size_t n = slen(base);
	if (ends_with(base, ".c"))
		n -= 2;
	return format("%.*s.s", (int)n, base);
}

int main(int argc, char **argv)
{
	parse_args(argc, argv);
	AsmInput *asm_inputs = xalloc(sizeof(AsmInput) * (inputs.len + 4));
	int nasm = 0;

	if (!opt_nostdlib && !opt_S && !opt_E) {
		char *crt0 = format("%s/usr/lib/crt0.s", sysroot);
		asm_inputs[nasm++] = (AsmInput){crt0, read_or_die(crt0)};
	}
	Chunk **tus = xalloc(sizeof(Chunk *) * (inputs.len + 2));
	char **tu_names = xalloc(sizeof(char *) * (inputs.len + 2));
	int ntu = 0;
	for (int i = 0; i < inputs.len; i++) {
		char *path = inputs.data[i];
		if (ends_with(path, ".s") || ends_with(path, ".S")) {
			if (opt_S || opt_E)
				continue;
			asm_inputs[nasm++] = (AsmInput){path, read_or_die(path)};
		} else if (ends_with(path, ".c")) {
			Chunk *chunks = compile_c(path);
			if (opt_E)
				continue;
			if (opt_S) {
				char *out = output ? output : asm_name(path);
				char *text = chunks_text(chunks, true);
				if (!os_write_file(out, text, slen(text)))
					fatal("cannot write %s", out);
				continue;
			}
			tu_names[ntu] = path;
			tus[ntu++] = chunks;
		} else {
			fatal("%s: unknown file type (expected .c or .s)", path);
		}
	}
	if (opt_S || opt_E)
		os_exit(0);
	if (!opt_nostdlib) {
		char *libc = format("%s/usr/lib/libc.c", sysroot);
		tu_names[ntu] = libc;
		tus[ntu++] = compile_c(libc);
	}
	if (opt_libm) {
		char *libm = format("%s/usr/lib/libm.c", sysroot);
		tu_names[ntu] = libm;
		tus[ntu++] = compile_c(libm);
	}
	mark_reachable(tus, ntu, asm_inputs, nasm);
	for (int i = 0; i < ntu; i++)
		asm_inputs[nasm++] = (AsmInput){tu_names[i], chunks_text(tus[i], false)};

	uint64_t t0 = os_ticks();
	AsmImage img;
	if (!assemble(asm_inputs, nasm, &img))
		os_exit(1);
	uint64_t t1 = os_ticks();
	Buf elf = elf_write(&img);
	if (!output)
		output = "a.out";
	if (!os_write_file(output, elf.data, elf.len))
		fatal("cannot write %s", output);
	if (opt_verbose)
		eprintf("gcc: assemble %d file(s): text %d bytes, data %d bytes, bss %d bytes (%d ms)\n"
			"gcc: wrote %s (%d bytes)\n",
			nasm, (int)img.text.len, (int)img.data.len, (int)img.bss_size, (int)(t1 - t0),
			output, (int)elf.len);
	os_exit(0);   /* Astra的用户程序不能从main返回 (没有crt0), 必须显式退出 */
}
