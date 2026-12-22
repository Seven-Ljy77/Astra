/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	/usr/bin/python: 运行文件、-c后面的代码, 或者进入交互模式
*/
#include "py.h"

#define STACK_SIZE (8ul << 20)
#define FRAMES_SIZE (16ul << 20)

static int g_argc;
static char **g_argv;

struct source { const char *s; size_t n; Str *file; int mode; };

static Val run_source(void *p)
{
	struct source *s = p;
	Code *c = compile(parse(s->s, s->n, s->file, s->mode == 's'), s->file, s->mode);
	return run_code(c, G.main->o.dict, NULL);
}

static void __attribute__((noreturn)) finish(int code)
{
	files_flush();
	out_flush();
	err_flush();
	os_exit(code);
}

/* 处理没有被捕获的异常; 返回退出码 */
static int report(Val e)
{
	if (exc_is(e, &e_SystemExit)) {
		Tuple *t = AS(Tuple, AS(Exc, e)->args);
		Val c = t->n ? t->a[0] : None;
		if (c == None)
			finish(0);
		if (IS(c, K_INT) || IS(c, K_BOOL))
			finish((int)SMV(int_bits('&', c, SM(255))));
		Val s = str_of(c);
		print_error_text(STR(s), AS(Str, s)->len);
		print_error_text("\n", 1);
		finish(1);
	}
	out_flush();
	print_exception(e);
	return 1;
}

static int run_all(const char *s, size_t n, const char *file)
{
	struct source src = {s, n, AS(Str, mk_str(file)), 'x'};
	Val e;
	return protect(run_source, &src, &e) ? 0 : report(e);
}

static Val do_read(void *p) { return file_readline(p); }

static Val do_parse(void *p)
{
	struct source *s = p;
	parse(s->s, s->n, s->file, true);
	return None;
}

/* 交互模式: 输入还不完整时用 "... " 提示继续; 复合语句以空行结束 */
static void interactive(void)
{
	static const char hello[] = "Python 3.10 (Astra). Type exit() or press Ctrl-D to leave.\n";
	out_write(hello, sizeof(hello) - 1);
	File *in = AS(File, get_attr(dget(G.modules, "sys"), lit("stdin")));
	Str *file = lit("<stdin>");
	for (;;) {
		Buf b = {0};
		bool block = false;
		Val line, e;
		for (;;) {
			out_write(b.n ? "... " : ">>> ", 4);
			out_flush();
			if (!protect(do_read, in, &line)) { // Ctrl-C: 放弃这次输入
				out_write("\nKeyboardInterrupt\n", 19);
				b.n = 0, block = false;
				continue;
			}
			uint32_t n = AS(Str, line)->len;
			if (n == 0) {
				out_write("\n", 1);
				if (b.n == 0)
					return;
				break;
			}
			buf_str(&b, line);
			bool blank = true;
			for (uint32_t i = 0; i < n; i++)
				blank &= STR(line)[i] == ' ' || STR(line)[i] == '\t' || STR(line)[i] == '\n';
			if (block && blank)
				break;
			struct source src = {b.s, b.n, file, 's'};
			if (protect(do_parse, &src, &e) ? !block : !parse_incomplete)
				break;
			block |= STR(line)[n >= 2 ? n - 2 : 0] == ':';
			if (!block && !parse_incomplete)
				break;
		}
		struct source src = {b.s, b.n, file, 's'};
		if (!protect(run_source, &src, &e)) {
			interrupted = false;
			report(e);
		}
	}
}

static void start(void)
{
	char *base = (char *)__builtin_frame_address(0) + 64;
	G.stack_limit = (char *)((uintptr_t)base - STACK_SIZE + (256 << 10));
	gc_init(base);
	G.fbase = G.ftop = os_heap(FRAMES_SIZE);
	if (!G.fbase)
		os_abort("not enough memory");
	G.fend = G.fbase + FRAMES_SIZE;
	G.limit = 1000;
	object_init();
	G.builtins = AS(Dict, mk_dict());
	G.modules = AS(Dict, mk_dict());
	G.files = AS(Dict, mk_dict());
	builtin_types_init();
	func_init();
	os_catch_interrupt(&interrupted);

	int i = 1;
	const char *code = NULL, *file = NULL;
	if (i < g_argc && seq(g_argv[i], "-V")) {
		out_write("Python 3.10 (Astra)\n", 20);
		finish(0);
	}
	if (i + 1 < g_argc && seq(g_argv[i], "-c"))
		code = g_argv[i + 1], i += 2;
	else if (i < g_argc && g_argv[i][0] == '-' && g_argv[i][1]) {
		static const char usage[] = "usage: python [-V] [-c code | file | -] [arguments]\n";
		print_error_text(usage, sizeof(usage) - 1);
		finish(2);
	} else if (i < g_argc)
		file = g_argv[i++];

	/* sys.argv[0]是脚本名; 模块在脚本所在的目录与/usr/lib/python里查找 */
	G.argv = mk_list(0);
	G.path = mk_list(0);
	list_push(AS(List, G.argv), mk_str(code ? "-c" : file ? file : ""));
	for (; i < g_argc; i++)
		list_push(AS(List, G.argv), mk_str(g_argv[i]));
	size_t dir = 0;
	for (size_t k = 0; file && file[k]; k++)
		if (file[k] == '/')
			dir = k ? k : 1;
	list_push(AS(List, G.path), mk_strn(file ? file : "", dir));
	list_push(AS(List, G.path), mk_str(PY_LIB));
	dset(G.modules, "sys", import_module(lit("sys")));
	G.main = new_obj(&t_module, sizeof(Module));
	G.main->name = lit("__main__");
	G.main->o.dict = AS(Dict, mk_dict());
	dset(G.main->o.dict, "__name__", (Val)G.main->name);
	dset(G.modules, "__main__", (Val)G.main);

	if (code)
		finish(run_all(code, slen(code), "<string>"));
	if (!file && os_isatty(0)) {
		interactive();
		finish(0);
	}
	if (!file || seq(file, "-")) { // 从标准输入读入整个程序
		Buf b = {0};
		char *tmp = gc_atomic(4096);
		for (long n; (n = os_read(0, tmp, 4096)) > 0;)
			buf_put(&b, tmp, n);
		finish(run_all(b.s, b.n, "<stdin>"));
	}
	size_t n;
	char *s = os_read_file(file, &n);
	if (!s) {
		Buf b = {0};
		buf_fmt(&b, "python: can't open file '%s'\n", file);
		print_error_text(b.s, b.n);
		finish(2);
	}
	dset(G.main->o.dict, "__file__", mk_str(file));
	finish(run_all(s, n, file));
}

/* 表达式、列表等可能嵌套很深, C函数会递归很多层: 换到一块大的栈上运行 */
int main(int argc, char **argv)
{
	g_argc = argc, g_argv = argv;
	char *stack = os_heap(STACK_SIZE);
	if (!stack)
		os_abort("not enough memory");
#if defined(__riscv)
	asm volatile("mv s1, sp\n mv sp, %0\n jalr %1\n mv sp, s1" : : "r"(stack + STACK_SIZE), "r"(start) : "s1", "ra", "memory");
#elif defined(__x86_64__)
	asm volatile("mov %%rsp, %%rbx\n mov %0, %%rsp\n call *%1\n mov %%rbx, %%rsp" : : "r"(stack + STACK_SIZE), "r"(start) : "rbx", "memory");
#else
	start();
#endif
	return 0;
}
