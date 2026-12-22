/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * asm.c: RISC-V (RV64IMFD + Zicsr) 两遍汇编器
 *
 * 输入: 若干个汇编源文件 (编译器生成的, 以及/usr/lib/crt0.s、用户手写的.s), 依次处理, 共用一张符号表
 * 输出: 代码段、数据段的字节和bss的大小, 符号已经全部解析成绝对地址 (不需要链接器)
 *
 * 第一遍: 只计算每条指令/数据的大小, 确定每个标签在段内的偏移
 * 布局:   代码段从0x1000开始, 数据段从代码段之后的下一页开始, bss紧跟数据段
 * 第二遍: 重新扫描一遍源码, 此时所有符号的地址都已知, 生成机器码
 *
 * 两遍得到的大小必须一致, 所以决定大小的东西 (li的立即数、.zero的长度、.align) 在第一遍就要能算出来
 *
 * 支持:
 *   - RV64I全部整数指令、M扩展乘除法、ecall/ebreak/fence、csr指令 (用户态可读time/cycle/instret)
 *   - F、D扩展 (单精度与双精度浮点) 的全部指令, 可以在末尾写舍入方式 (rne rtz rdn rup rmm dyn)
 *            伪指令 fmv.s/d fabs fneg fgt fge frcsr fscsr frrm fsrm frflags fsflags
 *   - 伪指令 nop li la lla mv not neg negw sext.w seqz snez sltz sgtz beqz bnez blez bgez bltz bgtz
 *            bgt ble bgtu bleu j jal(单操作数) jr jalr(单操作数) ret call tail csrr csrw rdtime rdcycle rdinstret
 *   - 伪指令 .text .data .bss .rodata .section .globl .align .p2align .balign .byte .half .short .word
 *            .long .dword .quad .string .asciz .ascii .zero .space .skip .equ .set (以及若干忽略的伪指令)
 *   - 标签、数字局部标签 (1: ... 1b / 1f)、表达式 (+ - * / % << >> & | ^ ~ 括号 . %hi() %lo())
 *   - 不生成压缩指令 (相当于 -march=rv64imfd)
 */
#include "gcc.h"

/* 只读数据单独收集, 最后接在代码后面 (同一个只读可执行段); 若与代码交错, 后面的指令就可能不再4字节对齐 */
enum { SEC_TEXT, SEC_DATA, SEC_BSS, SEC_RODATA, NSEC };
static const char *sec_names[NSEC] = {".text", ".data", ".bss", ".rodata"};

#define TEXT_BASE 0x1000

typedef struct Sym {
	char *name;
	bool defined;
	int sec;
	uint64_t off;
	/* .equ/.set定义的符号: 保存表达式, 用到时再求值 */
	bool is_equ;
	char *equ_expr;
	char *equ_file;
	int equ_line;
	bool evaluating;
	char *file;
	int line;
} Sym;

/* 数字局部标签 N: 按出现顺序记录每次定义的位置 */
typedef struct NumLabel {
	int count;          // 本遍已经经过的定义次数
	int ndef;
	int cap;
	int *sec;
	uint64_t *off;
} NumLabel;

static HashMap syms;
static HashMap numlabels;
static int pass;
static int cur_sec;
static uint64_t sec_off[NSEC];
static uint64_t sec_size[NSEC];
static uint64_t sec_base[NSEC];
static Buf *out_text, *out_data;
static Buf out_rodata;
static char *cur_file;
static int cur_line;
/* 由C编译而来的汇编里有 .file 1 "x.c" 和 .loc 1 行号: 报错时给出C源文件的行号 */
static char *src_file;
static int src_line;
static int nerrors;

/* 表达式的值: 第一遍中依赖地址的值还不知道 */
typedef struct Val {
	int64_t v;
	bool unresolved;
} Val;

static void asm_error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	Buf b = {0};
	if (src_file && src_line)
		buf_printf(&b, "%s:%d: error: ", src_file, src_line);
	else
		buf_printf(&b, "%s:%d: error: ", cur_file, cur_line);
	buf_vprintf(&b, fmt, ap);
	buf_putc(&b, '\n');
	os_write(2, b.data, b.len);
	va_end(ap);
	nerrors++;
	if (nerrors >= 20) {
		eprintf("too many errors\n");
		os_exit(1);
	}
}

/* 出错时直接放弃这一行 (用长跳转不方便, 这里用标志位逐层返回) */
static bool line_failed;
#define FAIL(...) do { asm_error(__VA_ARGS__); line_failed = true; return; } while (0)
#define FAILV(v, ...) do { asm_error(__VA_ARGS__); line_failed = true; return v; } while (0)

/* ---------------- 词法辅助 ---------------- */

static bool is_ident_start(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.' || c == '$';
}

static bool is_ident_char(char c)
{
	return is_ident_start(c) || (c >= '0' && c <= '9');
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

static char *skip_space(char *p)
{
	while (is_space(*p))
		p++;
	return p;
}

static char *trim(char *s)
{
	s = skip_space(s);
	size_t n = slen(s);
	while (n > 0 && is_space(s[n - 1]))
		s[--n] = '\0';
	return s;
}

/* ---------------- 寄存器 ---------------- */

static int parse_reg(const char *s)
{
	static const char *abi[32] = {
		"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2",
		"s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
		"a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
		"s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
	};
	for (int i = 0; i < 32; i++)
		if (seq(s, abi[i]))
			return i;
	if (seq(s, "fp"))
		return 8;
	if (s[0] == 'x' && s[1] >= '0' && s[1] <= '9') {
		int n = 0;
		const char *p = s + 1;
		while (*p >= '0' && *p <= '9')
			n = n * 10 + (*p++ - '0');
		if (*p == '\0' && n < 32)
			return n;
	}
	return -1;
}

static int parse_freg(const char *s)
{
	static const char *abi[32] = {
		"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7",
		"fs0", "fs1", "fa0", "fa1", "fa2", "fa3", "fa4", "fa5",
		"fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
		"fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11",
	};
	for (int i = 0; i < 32; i++)
		if (seq(s, abi[i]))
			return i;
	/* f0 ~ f31 */
	if (s[0] == 'f' && s[1] >= '0' && s[1] <= '9') {
		int n = s[1] - '0';
		if (s[2] == '\0')
			return n;
		if (n && s[2] >= '0' && s[2] <= '9' && s[3] == '\0' && n * 10 + s[2] - '0' < 32)
			return n * 10 + s[2] - '0';
	}
	return -1;
}

/* ---------------- 符号 ---------------- */

static Sym *get_sym(const char *name, int len)
{
	Sym *s = hashmap_get2(&syms, name, len);
	if (!s) {
		s = xalloc(sizeof(Sym));
		s->name = xstrndup(name, len);
		hashmap_put2(&syms, s->name, len, s);
	}
	return s;
}

static Val eval_expr(char *s);

static Val sym_value(Sym *s)
{
	Val r = {0, false};
	if (s->is_equ) {
		if (s->evaluating)
			FAILV(r, "recursive definition of '%s'", s->name);
		s->evaluating = true;
		char *f = cur_file;
		int l = cur_line;
		r = eval_expr(xstrdup(s->equ_expr));
		cur_file = f;
		cur_line = l;
		s->evaluating = false;
		return r;
	}
	if (!s->defined) {
		if (pass == 2)
			FAILV(r, "undefined reference to '%s'", s->name);
		r.unresolved = true;
		return r;
	}
	if (pass == 1) {
		r.unresolved = true;
		return r;
	}
	r.v = (int64_t)(sec_base[s->sec] + s->off);
	return r;
}

static NumLabel *get_numlabel(int n)
{
	char key[16];
	int k = 0;
	if (n == 0)
		key[k++] = '0';
	char rev[16];
	int r = 0;
	while (n) {
		rev[r++] = '0' + n % 10;
		n /= 10;
	}
	while (r)
		key[k++] = rev[--r];
	NumLabel *nl = hashmap_get2(&numlabels, key, k);
	if (!nl) {
		nl = xalloc(sizeof(NumLabel));
		hashmap_put2(&numlabels, xstrndup(key, k), k, nl);
	}
	return nl;
}

static void define_numlabel(int n)
{
	NumLabel *nl = get_numlabel(n);
	if (pass == 1) {
		if (nl->ndef == nl->cap) {
			int cap = nl->cap ? nl->cap * 2 : 8;
			int *ns = xalloc(sizeof(int) * cap);
			uint64_t *no = xalloc(sizeof(uint64_t) * cap);
			for (int i = 0; i < nl->ndef; i++) {
				ns[i] = nl->sec[i];
				no[i] = nl->off[i];
			}
			nl->sec = ns;
			nl->off = no;
			nl->cap = cap;
		}
		nl->sec[nl->ndef] = cur_sec;
		nl->off[nl->ndef] = sec_off[cur_sec];
		nl->ndef++;
	}
	nl->count++;
}

/* 1f: 下一个"1:"; 1b: 上一个"1:" */
static Val numlabel_value(int n, char dir)
{
	Val r = {0, false};
	NumLabel *nl = get_numlabel(n);
	int idx = dir == 'b' ? nl->count - 1 : nl->count;
	if (pass == 1) {
		r.unresolved = true;
		return r;
	}
	if (idx < 0 || idx >= nl->ndef)
		FAILV(r, "undefined local label '%d%c'", n, dir);
	r.v = (int64_t)(sec_base[nl->sec[idx]] + nl->off[idx]);
	return r;
}

static void define_label(const char *name, int len)
{
	Sym *s = get_sym(name, len);
	if (pass == 1) {
		if (s->defined || s->is_equ)
			FAIL("symbol '%s' is already defined (at %s:%d)", s->name, s->file, s->line);
		s->defined = true;
		s->sec = cur_sec;
		s->off = sec_off[cur_sec];
		s->file = cur_file;
		s->line = cur_line;
	} else if (s->sec != cur_sec || s->off != sec_off[cur_sec]) {
		FAIL("internal error: label '%s' moved between passes", s->name);
	}
}

/* ---------------- 表达式求值 ---------------- */

static char *ep;   // 表达式解析位置

static Val e_or(void);

static int64_t lo12(int64_t v)
{
	return ((v & 0xfff) ^ 0x800) - 0x800;
}

static int64_t hi20(int64_t v)
{
	return ((v + 0x800) >> 12) & 0xfffff;
}

static Val e_primary(void)
{
	Val r = {0, false};
	ep = skip_space(ep);
	char c = *ep;
	if (c == '(') {
		ep++;
		r = e_or();
		ep = skip_space(ep);
		if (*ep != ')')
			FAILV(r, "expected ')' in expression");
		ep++;
		return r;
	}
	if (c == '%') {
		/* %hi(x) / %lo(x): lui/addi配对使用的绝对地址高20位、低12位 */
		bool hi = starts_with(ep, "%hi(");
		bool lo = starts_with(ep, "%lo(");
		if (!hi && !lo)
			FAILV(r, "unsupported relocation operator");
		ep += 3;
		r = e_primary();
		if (!r.unresolved)
			r.v = hi ? hi20(r.v) : lo12(r.v);
		return r;
	}
	if (c >= '0' && c <= '9') {
		char *start = ep;
		int base = 10;
		if (c == '0' && (ep[1] == 'x' || ep[1] == 'X')) {
			base = 16;
			ep += 2;
		} else if (c == '0' && (ep[1] == 'b' || ep[1] == 'B') && (ep[2] == '0' || ep[2] == '1')) {
			base = 2;
			ep += 2;
		}
		uint64_t v = 0;
		bool any = false;
		while (1) {
			int d;
			char ch = *ep;
			if (ch >= '0' && ch <= '9')
				d = ch - '0';
			else if (ch >= 'a' && ch <= 'f')
				d = ch - 'a' + 10;
			else if (ch >= 'A' && ch <= 'F')
				d = ch - 'A' + 10;
			else
				break;
			if (d >= base)
				break;
			v = v * base + d;
			ep++;
			any = true;
		}
		/* 数字局部标签的引用: 1f / 1b */
		if (base == 10 && (*ep == 'f' || *ep == 'b') && !is_ident_char(ep[1]))
			return numlabel_value((int)v, *ep++);
		if (!any || is_ident_char(*ep))
			FAILV(r, "bad number '%.*s'", (int)(ep - start) + 1, start);
		r.v = (int64_t)v;
		return r;
	}
	if (c == '\'') {
		ep++;
		int ch = (unsigned char)*ep++;
		if (ch == '\\') {
			char e = *ep++;
			ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? 0 : e;
		}
		if (*ep == '\'')
			ep++;
		r.v = ch;
		return r;
	}
	if (c == '.' && !is_ident_char(ep[1])) {
		ep++;
		if (pass == 1) {
			r.unresolved = true;
			return r;
		}
		r.v = (int64_t)(sec_base[cur_sec] + sec_off[cur_sec]);
		return r;
	}
	if (is_ident_start(c)) {
		char *start = ep;
		while (is_ident_char(*ep))
			ep++;
		return sym_value(get_sym(start, (int)(ep - start)));
	}
	FAILV(r, "bad expression near '%s'", ep);
}

static Val e_unary(void)
{
	ep = skip_space(ep);
	if (*ep == '-') {
		ep++;
		Val r = e_unary();
		r.v = -r.v;
		return r;
	}
	if (*ep == '+') {
		ep++;
		return e_unary();
	}
	if (*ep == '~') {
		ep++;
		Val r = e_unary();
		r.v = ~r.v;
		return r;
	}
	return e_primary();
}

static Val combine(Val a, Val b, char op)
{
	Val r = {0, a.unresolved || b.unresolved};
	if (r.unresolved)
		return r;
	switch (op) {
	case '+': r.v = a.v + b.v; break;
	case '-': r.v = a.v - b.v; break;
	case '*': r.v = a.v * b.v; break;
	case '/':
	case '%':
		if (b.v == 0)
			FAILV(r, "division by zero in expression");
		r.v = op == '/' ? a.v / b.v : a.v % b.v;
		break;
	case '<': r.v = (int64_t)((uint64_t)a.v << (b.v & 63)); break;
	case '>': r.v = a.v >> (b.v & 63); break;
	case '&': r.v = a.v & b.v; break;
	case '|': r.v = a.v | b.v; break;
	case '^': r.v = a.v ^ b.v; break;
	}
	return r;
}

static Val e_mul(void)
{
	Val r = e_unary();
	while (!line_failed) {
		ep = skip_space(ep);
		char c = *ep;
		if (c != '*' && c != '/' && c != '%')
			break;
		ep++;
		r = combine(r, e_unary(), c);
	}
	return r;
}

static Val e_add(void)
{
	Val r = e_mul();
	while (!line_failed) {
		ep = skip_space(ep);
		char c = *ep;
		if (c != '+' && c != '-')
			break;
		ep++;
		r = combine(r, e_mul(), c);
	}
	return r;
}

static Val e_shift(void)
{
	Val r = e_add();
	while (!line_failed) {
		ep = skip_space(ep);
		if (ep[0] == '<' && ep[1] == '<') {
			ep += 2;
			r = combine(r, e_add(), '<');
		} else if (ep[0] == '>' && ep[1] == '>') {
			ep += 2;
			r = combine(r, e_add(), '>');
		} else {
			break;
		}
	}
	return r;
}

static Val e_and(void)
{
	Val r = e_shift();
	while (!line_failed && *(ep = skip_space(ep)) == '&') {
		ep++;
		r = combine(r, e_shift(), '&');
	}
	return r;
}

static Val e_xor(void)
{
	Val r = e_and();
	while (!line_failed && *(ep = skip_space(ep)) == '^') {
		ep++;
		r = combine(r, e_and(), '^');
	}
	return r;
}

static Val e_or(void)
{
	Val r = e_xor();
	while (!line_failed && *(ep = skip_space(ep)) == '|') {
		ep++;
		r = combine(r, e_xor(), '|');
	}
	return r;
}

static Val eval_expr(char *s)
{
	char *saved = ep;
	ep = s;
	Val r = e_or();
	ep = skip_space(ep);
	if (!line_failed && *ep != '\0')
		asm_error("junk at end of expression: '%s'", ep), line_failed = true;
	ep = saved;
	return r;
}

/* 必须在第一遍就能算出来的常量 (决定大小的地方) */
static int64_t const_value(char *s, const char *what)
{
	Val v = eval_expr(s);
	if (v.unresolved && !line_failed)
		FAILV(0, "%s must be a constant (labels are not allowed here)", what);
	return v.v;
}

/* ---------------- 输出 ---------------- */

static void emit_bytes(const void *p, size_t n)
{
	if (cur_sec == SEC_BSS) {
		/* bss只占空间, 不能放数据 (允许全0) */
		const unsigned char *b = p;
		for (size_t i = 0; i < n; i++)
			if (b[i] != 0)
				FAIL("cannot put initialized data into .bss");
		sec_off[cur_sec] += n;
		return;
	}
	if (pass == 2)
		buf_write(cur_sec == SEC_TEXT ? out_text : cur_sec == SEC_RODATA ? &out_rodata : out_data, p, n);
	sec_off[cur_sec] += n;
}

static void emit_int(uint64_t v, int size)
{
	unsigned char b[8];
	for (int i = 0; i < size; i++)
		b[i] = (unsigned char)(v >> (8 * i));
	emit_bytes(b, size);
}

static void emit_inst(uint32_t inst)
{
	if (cur_sec != SEC_TEXT)
		FAIL("instructions must be in .text (current section is %s)", sec_names[cur_sec]);
	emit_int(inst, 4);
}

static void do_align(uint64_t align)
{
	if (align == 0 || (align & (align - 1)))
		FAIL("alignment must be a power of 2");
	if (align > 4096)
		FAIL("alignment larger than a page is not supported");
	while (sec_off[cur_sec] % align) {
		/* 代码段用nop填充 */
		if (cur_sec == SEC_TEXT && sec_off[cur_sec] % 4 == 0 && align >= 4)
			emit_int(0x00000013, 4);
		else
			emit_int(0, 1);
	}
}

/* ---------------- 指令编码 ---------------- */

static bool fits_signed(int64_t v, int bits)
{
	int64_t lim = (int64_t)1 << (bits - 1);
	return v >= -lim && v < lim;
}

static uint32_t enc_r(int op, int f3, int f7, int rd, int rs1, int rs2)
{
	return (uint32_t)f7 << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 | (uint32_t)rd << 7 | op;
}

static uint32_t enc_i(int op, int f3, int rd, int rs1, int64_t imm)
{
	return (uint32_t)(imm & 0xfff) << 20 | (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 | (uint32_t)rd << 7 | op;
}

static uint32_t enc_s(int op, int f3, int rs1, int rs2, int64_t imm)
{
	return (uint32_t)((imm >> 5) & 0x7f) << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 |
	       (uint32_t)f3 << 12 | (uint32_t)(imm & 0x1f) << 7 | op;
}

static uint32_t enc_b(int f3, int rs1, int rs2, int64_t off)
{
	return (uint32_t)((off >> 12) & 1) << 31 | (uint32_t)((off >> 5) & 0x3f) << 25 | (uint32_t)rs2 << 20 |
	       (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 | (uint32_t)((off >> 1) & 0xf) << 8 |
	       (uint32_t)((off >> 11) & 1) << 7 | 0x63;
}

static uint32_t enc_u(int op, int rd, int64_t imm20)
{
	return (uint32_t)(imm20 & 0xfffff) << 12 | (uint32_t)rd << 7 | op;
}

static uint32_t enc_j(int rd, int64_t off)
{
	return (uint32_t)((off >> 20) & 1) << 31 | (uint32_t)((off >> 1) & 0x3ff) << 21 |
	       (uint32_t)((off >> 11) & 1) << 20 | (uint32_t)((off >> 12) & 0xff) << 12 | (uint32_t)rd << 7 | 0x6f;
}

/* ---------------- 操作数 ---------------- */

#define MAX_OPS 64   // 数据伪指令(.byte等)一行可以有很多个操作数
static char *ops[MAX_OPS];
static int nops;

/* 按顶层逗号切分操作数 (括号和引号里的逗号不算) */
static bool split_operands(char *s)
{
	nops = 0;
	s = trim(s);
	if (*s == '\0')
		return true;
	int depth = 0;
	char *start = s;
	for (char *p = s;; p++) {
		if (*p == '(')
			depth++;
		else if (*p == ')')
			depth--;
		else if (*p == '\'' && p[1]) {
			p += (p[1] == '\\') ? 2 : 1;
			if (p[1] == '\'')
				p++;
		} else if ((*p == ',' && depth == 0) || *p == '\0') {
			bool end = *p == '\0';
			*p = '\0';
			if (nops == MAX_OPS) {
				asm_error("too many operands");
				return false;
			}
			ops[nops++] = trim(start);
			if (end)
				break;
			start = p + 1;
		}
	}
	return true;
}

static int reg_op(int i)
{
	if (i >= nops)
		FAILV(0, "missing operand");
	int r = parse_reg(ops[i]);
	if (r < 0)
		FAILV(0, "expected a register, got '%s'", ops[i]);
	return r;
}

static int freg_op(int i)
{
	if (i >= nops)
		FAILV(0, "missing operand");
	int r = parse_freg(ops[i]);
	if (r < 0)
		FAILV(0, "expected a floating-point register, got '%s'", ops[i]);
	return r;
}

static bool expect_ops(const char *name, int n)
{
	if (nops != n) {
		asm_error("'%s' takes %d operand%s, got %d", name, n, n == 1 ? "" : "s", nops);
		line_failed = true;
		return false;
	}
	return true;
}

/* 内存操作数 off(reg), off可以省略或是 %lo(sym) */
static void mem_op(int i, int64_t *off, int *reg)
{
	*off = 0;
	*reg = 0;
	if (i >= nops)
		FAIL("missing memory operand");
	char *s = ops[i];
	size_t n = slen(s);
	if (n == 0 || s[n - 1] != ')')
		FAIL("expected a memory operand like 8(sp), got '%s'", s);
	/* 找到最后一组括号的'(' */
	int depth = 0;
	long k;
	for (k = (long)n - 1; k >= 0; k--) {
		if (s[k] == ')')
			depth++;
		else if (s[k] == '(' && --depth == 0)
			break;
	}
	if (k < 0)
		FAIL("unbalanced parentheses in '%s'", s);
	char *inner = xstrndup(s + k + 1, n - k - 2);
	*reg = parse_reg(trim(inner));
	if (*reg < 0)
		FAIL("expected a base register in '%s'", s);
	char *prefix = trim(xstrndup(s, k));
	if (*prefix) {
		Val v = eval_expr(prefix);
		*off = v.v;
	}
}

static int64_t imm_op(int i)
{
	if (i >= nops)
		FAILV(0, "missing operand");
	return eval_expr(ops[i]).v;
}

static void check_imm12(int64_t v)
{
	if (pass == 2 && !fits_signed(v, 12))
		FAIL("immediate %ld out of range [-2048, 2047]", (long)v);
}

/* 分支/跳转的目标: 返回相对当前指令的偏移 */
static int64_t target_op(int i, int bits)
{
	Val v = eval_expr(ops[i]);
	if (pass == 1 || line_failed)
		return 0;
	int64_t off = v.v - (int64_t)(sec_base[SEC_TEXT] + sec_off[SEC_TEXT]);
	if (!fits_signed(off, bits))
		FAILV(0, "branch target '%s' out of range (offset %ld)", ops[i], (long)off);
	if (off & 1)
		FAILV(0, "branch target is not aligned");
	return off;
}

/* ---------------- li: 生成任意64位常量的指令序列 ---------------- */

typedef struct { int kind; int64_t imm; } LiStep;   // kind: 0 lui, 1 addi, 2 addiw, 3 slli

/* nested: 作为更长序列的高位部分时, 单条指令也用addiw (与GNU as的选择一致, 结果相同) */
static int li_seq(int64_t v, LiStep *st, bool nested)
{
	if (fits_signed(v, 32)) {
		int n = 0;
		int64_t hi = hi20(v), lo = lo12(v);
		if (hi) {
			st[n++] = (LiStep){0, hi};
			if (lo)
				st[n++] = (LiStep){2, lo};
		} else {
			st[n++] = (LiStep){nested ? 2 : 1, lo};
		}
		return n;
	}
	/* 先造出高位部分, 左移, 再加上低12位 (与LLVM的RISCVMatInt思路相同) */
	int64_t lo = lo12(v);
	uint64_t hi52 = ((uint64_t)v + 0x800) >> 12;
	int shift = 12;
	while (!(hi52 & 1)) {
		hi52 >>= 1;
		shift++;
	}
	/* 把hi52按 64-shift 位做符号扩展 */
	int bits = 64 - shift;
	int64_t h = (int64_t)(hi52 << (64 - bits)) >> (64 - bits);
	int n = li_seq(h, st, true);
	st[n++] = (LiStep){3, shift};
	if (lo)
		st[n++] = (LiStep){1, lo};
	return n;
}

static void emit_li(int rd, int64_t v)
{
	LiStep st[16];
	int n = li_seq(v, st, false);
	int src = 0;
	for (int i = 0; i < n; i++) {
		switch (st[i].kind) {
		case 0: emit_inst(enc_u(0x37, rd, st[i].imm)); src = rd; break;
		case 1: emit_inst(enc_i(0x13, 0, rd, src, st[i].imm)); src = rd; break;
		case 2: emit_inst(enc_i(0x1b, 0, rd, src, st[i].imm)); src = rd; break;
		case 3: emit_inst(enc_i(0x13, 1, rd, rd, st[i].imm)); break;
		}
	}
}

/* auipc + 第二条指令的pc相对寻址, 用于la/call/tail */
static void emit_pcrel_pair(int rd, char *symexpr, int second_op, int second_f3, int second_rd)
{
	Val v = eval_expr(symexpr);
	int64_t off = 0;
	if (pass == 2 && !line_failed) {
		off = v.v - (int64_t)(sec_base[SEC_TEXT] + sec_off[SEC_TEXT]);
		if (!fits_signed(off, 32))
			FAIL("address of '%s' out of range", symexpr);
	}
	emit_inst(enc_u(0x17, rd, hi20(off)));
	emit_inst(enc_i(second_op, second_f3, second_rd, rd, lo12(off)));
}

/* ---------------- 指令表 ---------------- */

typedef struct {
	const char *name;
	char fmt;       // R I L S B U J H(64位移位) W(32位移位) C(csr) K(csr立即数) E(固定编码)
	uint8_t op;
	uint8_t f3;
	uint32_t f7;    // R型的funct7 / 移位的高位 / E型的完整编码
} Inst;

static const Inst insts[] = {
	{"lui", 'U', 0x37, 0, 0}, {"auipc", 'U', 0x17, 0, 0},
	{"beq", 'B', 0x63, 0, 0}, {"bne", 'B', 0x63, 1, 0}, {"blt", 'B', 0x63, 4, 0},
	{"bge", 'B', 0x63, 5, 0}, {"bltu", 'B', 0x63, 6, 0}, {"bgeu", 'B', 0x63, 7, 0},
	{"lb", 'L', 0x03, 0, 0}, {"lh", 'L', 0x03, 1, 0}, {"lw", 'L', 0x03, 2, 0}, {"ld", 'L', 0x03, 3, 0},
	{"lbu", 'L', 0x03, 4, 0}, {"lhu", 'L', 0x03, 5, 0}, {"lwu", 'L', 0x03, 6, 0},
	{"sb", 'S', 0x23, 0, 0}, {"sh", 'S', 0x23, 1, 0}, {"sw", 'S', 0x23, 2, 0}, {"sd", 'S', 0x23, 3, 0},
	{"addi", 'I', 0x13, 0, 0}, {"slti", 'I', 0x13, 2, 0}, {"sltiu", 'I', 0x13, 3, 0},
	{"xori", 'I', 0x13, 4, 0}, {"ori", 'I', 0x13, 6, 0}, {"andi", 'I', 0x13, 7, 0},
	{"slli", 'H', 0x13, 1, 0x00}, {"srli", 'H', 0x13, 5, 0x00}, {"srai", 'H', 0x13, 5, 0x10},
	{"add", 'R', 0x33, 0, 0x00}, {"sub", 'R', 0x33, 0, 0x20}, {"sll", 'R', 0x33, 1, 0},
	{"slt", 'R', 0x33, 2, 0}, {"sltu", 'R', 0x33, 3, 0}, {"xor", 'R', 0x33, 4, 0},
	{"srl", 'R', 0x33, 5, 0x00}, {"sra", 'R', 0x33, 5, 0x20}, {"or", 'R', 0x33, 6, 0}, {"and", 'R', 0x33, 7, 0},
	{"addiw", 'I', 0x1b, 0, 0},
	{"slliw", 'W', 0x1b, 1, 0x00}, {"srliw", 'W', 0x1b, 5, 0x00}, {"sraiw", 'W', 0x1b, 5, 0x20},
	{"addw", 'R', 0x3b, 0, 0x00}, {"subw", 'R', 0x3b, 0, 0x20}, {"sllw", 'R', 0x3b, 1, 0},
	{"srlw", 'R', 0x3b, 5, 0x00}, {"sraw", 'R', 0x3b, 5, 0x20},
	{"mul", 'R', 0x33, 0, 1}, {"mulh", 'R', 0x33, 1, 1}, {"mulhsu", 'R', 0x33, 2, 1}, {"mulhu", 'R', 0x33, 3, 1},
	{"div", 'R', 0x33, 4, 1}, {"divu", 'R', 0x33, 5, 1}, {"rem", 'R', 0x33, 6, 1}, {"remu", 'R', 0x33, 7, 1},
	{"mulw", 'R', 0x3b, 0, 1}, {"divw", 'R', 0x3b, 4, 1}, {"divuw", 'R', 0x3b, 5, 1},
	{"remw", 'R', 0x3b, 6, 1}, {"remuw", 'R', 0x3b, 7, 1},
	{"csrrw", 'C', 0x73, 1, 0}, {"csrrs", 'C', 0x73, 2, 0}, {"csrrc", 'C', 0x73, 3, 0},
	{"csrrwi", 'K', 0x73, 5, 0}, {"csrrsi", 'K', 0x73, 6, 0}, {"csrrci", 'K', 0x73, 7, 0},
	{"ecall", 'E', 0, 0, 0x00000073}, {"ebreak", 'E', 0, 0, 0x00100073},
	{"fence", 'E', 0, 0, 0x0ff0000f}, {"fence.i", 'E', 0, 0, 0x0000100f},
	{NULL, 0, 0, 0, 0},
};

static int csr_op(int i)
{
	if (i >= nops)
		FAILV(0, "missing csr operand");
	if (seq(ops[i], "fflags")) return 0x001;
	if (seq(ops[i], "frm")) return 0x002;
	if (seq(ops[i], "fcsr")) return 0x003;
	if (seq(ops[i], "cycle")) return 0xc00;
	if (seq(ops[i], "time")) return 0xc01;
	if (seq(ops[i], "instret")) return 0xc02;
	int64_t v = imm_op(i);
	if (v < 0 || v > 0xfff)
		FAILV(0, "bad csr number");
	return (int)v;
}

static void assemble_table_inst(const Inst *in)
{
	const char *nm = in->name;
	switch (in->fmt) {
	case 'R':
		if (!expect_ops(nm, 3)) return;
		emit_inst(enc_r(in->op, in->f3, in->f7, reg_op(0), reg_op(1), reg_op(2)));
		return;
	case 'I': {
		if (!expect_ops(nm, 3)) return;
		int rd = reg_op(0), rs1 = reg_op(1);
		int64_t imm = imm_op(2);
		check_imm12(imm);
		emit_inst(enc_i(in->op, in->f3, rd, rs1, imm));
		return;
	}
	case 'H':
	case 'W': {
		if (!expect_ops(nm, 3)) return;
		int rd = reg_op(0), rs1 = reg_op(1);
		int64_t sh = imm_op(2);
		int max = in->fmt == 'H' ? 63 : 31;
		if (pass == 2 && (sh < 0 || sh > max))
			FAIL("shift amount %ld out of range [0, %d]", (long)sh, max);
		int64_t imm = in->fmt == 'H' ? ((int64_t)in->f7 << 6 | (sh & 63)) : ((int64_t)in->f7 << 5 | (sh & 31));
		emit_inst(enc_i(in->op, in->f3, rd, rs1, imm));
		return;
	}
	case 'L': {
		if (!expect_ops(nm, 2)) return;
		int rd = reg_op(0), base;
		int64_t off;
		mem_op(1, &off, &base);
		check_imm12(off);
		emit_inst(enc_i(in->op, in->f3, rd, base, off));
		return;
	}
	case 'S': {
		if (!expect_ops(nm, 2)) return;
		int rs2 = reg_op(0), base;
		int64_t off;
		mem_op(1, &off, &base);
		check_imm12(off);
		emit_inst(enc_s(in->op, in->f3, base, rs2, off));
		return;
	}
	case 'B': {
		if (!expect_ops(nm, 3)) return;
		int rs1 = reg_op(0), rs2 = reg_op(1);
		emit_inst(enc_b(in->f3, rs1, rs2, target_op(2, 13)));
		return;
	}
	case 'U': {
		if (!expect_ops(nm, 2)) return;
		int rd = reg_op(0);
		int64_t imm = imm_op(1);
		if (pass == 2 && (imm < -0x80000 || imm > 0xfffff))
			FAIL("immediate %ld out of range for %s", (long)imm, nm);
		emit_inst(enc_u(in->op, rd, imm));
		return;
	}
	case 'C': {
		if (!expect_ops(nm, 3)) return;
		int rd = reg_op(0), csr = csr_op(1), rs1 = reg_op(2);
		emit_inst(enc_i(in->op, in->f3, rd, rs1, csr));
		return;
	}
	case 'K': {
		if (!expect_ops(nm, 3)) return;
		int rd = reg_op(0), csr = csr_op(1);
		int64_t u = imm_op(2);
		if (pass == 2 && (u < 0 || u > 31))
			FAIL("csr immediate out of range [0, 31]");
		emit_inst(enc_i(in->op, in->f3, rd, (int)u, csr));
		return;
	}
	case 'E':
		if (nops != 0 && !seq(nm, "fence"))
			FAIL("'%s' takes no operands", nm);
		emit_inst(in->f7);
		return;
	}
}

/* ---------------- 浮点指令 ---------------- */

/*
	名字不带 .s/.d 后缀的 (fmt为真) 两种精度各有一条, 编码只差funct7的最低位
	ops: 每个操作数一个字母, 大写是浮点寄存器, 小写是整数寄存器 (D/d 目的, S/s 源1, T 源2)
	rs2: 没有第二个源操作数时, 这个字段用来区分转换的类型
	f3:  RM表示这个字段是舍入方式: 可以作为最后一个操作数写出来, 省略时由fcsr决定 (dyn);
	     RM0的转换不会有舍入, GNU as省略时填0
*/
enum { RM = 8, RM0 = 9 };
typedef struct {
	const char *name;
	bool fmt;
	const char *ops;
	uint8_t f7, f3, rs2;
} FInst;

static const FInst finsts[] = {
	{"fadd", true, "DST", 0x00, RM}, {"fsub", true, "DST", 0x04, RM},
	{"fmul", true, "DST", 0x08, RM}, {"fdiv", true, "DST", 0x0c, RM}, {"fsqrt", true, "DS", 0x2c, RM},
	{"fsgnj", true, "DST", 0x10, 0}, {"fsgnjn", true, "DST", 0x10, 1}, {"fsgnjx", true, "DST", 0x10, 2},
	{"fmin", true, "DST", 0x14, 0}, {"fmax", true, "DST", 0x14, 1},
	{"fle", true, "dST", 0x50, 0}, {"flt", true, "dST", 0x50, 1}, {"feq", true, "dST", 0x50, 2},
	{"fge", true, "dTS", 0x50, 0}, {"fgt", true, "dTS", 0x50, 1},   /* a >= b 就是 b <= a */
	{"fclass", true, "dS", 0x70, 1},
	{"fcvt.w.s", false, "dS", 0x60, RM, 0}, {"fcvt.wu.s", false, "dS", 0x60, RM, 1},
	{"fcvt.l.s", false, "dS", 0x60, RM, 2}, {"fcvt.lu.s", false, "dS", 0x60, RM, 3},
	{"fcvt.s.w", false, "Ds", 0x68, RM, 0}, {"fcvt.s.wu", false, "Ds", 0x68, RM, 1},
	{"fcvt.s.l", false, "Ds", 0x68, RM, 2}, {"fcvt.s.lu", false, "Ds", 0x68, RM, 3},
	{"fcvt.w.d", false, "dS", 0x61, RM, 0}, {"fcvt.wu.d", false, "dS", 0x61, RM, 1},
	{"fcvt.l.d", false, "dS", 0x61, RM, 2}, {"fcvt.lu.d", false, "dS", 0x61, RM, 3},
	{"fcvt.d.w", false, "Ds", 0x69, RM0, 0}, {"fcvt.d.wu", false, "Ds", 0x69, RM0, 1},
	{"fcvt.d.l", false, "Ds", 0x69, RM, 2}, {"fcvt.d.lu", false, "Ds", 0x69, RM, 3},
	{"fcvt.s.d", false, "DS", 0x20, RM, 1}, {"fcvt.d.s", false, "DS", 0x21, RM0, 0},
	{"fmv.x.w", false, "dS", 0x70, 0}, {"fmv.w.x", false, "Ds", 0x78, 0},
	{"fmv.x.s", false, "dS", 0x70, 0}, {"fmv.s.x", false, "Ds", 0x78, 0},
	{"fmv.x.d", false, "dS", 0x71, 0}, {"fmv.d.x", false, "Ds", 0x79, 0},
	{NULL},
};

static int rounding_mode(const char *s)
{
	static const char *rm[] = {"rne", "rtz", "rdn", "rup", "rmm", "", "", "dyn"};
	for (int i = 0; i < 8; i++)
		if (*s && seq(s, rm[i]))
			return i;
	FAILV(0, "unknown rounding mode '%s'", s);
}

/* 能识别就汇编并返回true */
static bool assemble_float_inst(char *name)
{
	if (name[0] != 'f')
		return false;
	/* 读写内存 */
	if (seq(name, "flw") || seq(name, "fld") || seq(name, "fsw") || seq(name, "fsd")) {
		if (!expect_ops(name, 2)) return true;
		int r = freg_op(0), base, f3 = name[2] == 'w' ? 2 : 3;
		int64_t off;
		mem_op(1, &off, &base);
		if (pass == 2 && !fits_signed(off, 12)) {
			asm_error("immediate %ld out of range [-2048, 2047]", (long)off);
			return true;
		}
		emit_inst(name[1] == 'l' ? enc_i(0x07, f3, r, base, off) : enc_s(0x27, f3, base, r, off));
		return true;
	}
	/* 读写fcsr及其两个字段 */
	static const struct { const char *rd, *wr; int csr; } fcsrs[] = {
		{"frflags", "fsflags", 1}, {"frrm", "fsrm", 2}, {"frcsr", "fscsr", 3},
	};
	for (int i = 0; i < 3; i++) {
		if (seq(name, fcsrs[i].rd)) {
			if (expect_ops(name, 1))
				emit_inst(enc_i(0x73, 2, reg_op(0), 0, fcsrs[i].csr));
			return true;
		}
		if (seq(name, fcsrs[i].wr)) {   /* 两个操作数时第一个得到旧值 */
			if (nops == 2 || expect_ops(name, 1))
				emit_inst(enc_i(0x73, 1, nops == 2 ? reg_op(0) : 0, reg_op(nops - 1), fcsrs[i].csr));
			return true;
		}
	}

	size_t n = slen(name);
	int dbl = n > 2 && name[n - 2] == '.' && name[n - 1] == 'd';
	bool sfx = dbl || (n > 2 && name[n - 2] == '.' && name[n - 1] == 's');
	char *stem = sfx ? xstrndup(name, n - 2) : name;

	/* 乘加: 四个寄存器 */
	static const char *fma[] = {"fmadd", "fmsub", "fnmsub", "fnmadd"};
	for (int i = 0; sfx && i < 4; i++) {
		if (!seq(stem, fma[i]))
			continue;
		int rm = 7;
		if (nops == 5)
			rm = rounding_mode(ops[4]);
		else if (!expect_ops(name, 4))
			return true;
		emit_inst(enc_r(0x43 + 4 * i, rm, freg_op(3) << 2 | dbl, freg_op(0), freg_op(1), freg_op(2)));
		return true;
	}
	/* 伪指令: 用符号注入实现的复制、取绝对值、取负 */
	static const char *sgn[] = {"fmv", "fneg", "fabs"};
	for (int i = 0; sfx && i < 3; i++) {
		if (seq(stem, sgn[i])) {
			if (expect_ops(name, 2))
				emit_inst(enc_r(0x53, i, 0x10 | dbl, freg_op(0), freg_op(1), freg_op(1)));
			return true;
		}
	}
	for (const FInst *in = finsts; in->name; in++) {
		if (in->fmt ? !sfx || !seq(stem, in->name) : !seq(name, in->name))
			continue;
		int want = (int)slen(in->ops), rm = in->f3 == RM ? 7 : in->f3 == RM0 ? 0 : in->f3;
		if (in->f3 >= RM && nops == want + 1)
			rm = rounding_mode(ops[want]);
		else if (!expect_ops(name, want))
			return true;
		int rd = 0, rs1 = 0, rs2 = in->rs2;
		for (int i = 0; i < want; i++) {
			char c = in->ops[i];
			if (c == 'D') rd = freg_op(i);
			else if (c == 'd') rd = reg_op(i);
			else if (c == 'S') rs1 = freg_op(i);
			else if (c == 's') rs1 = reg_op(i);
			else rs2 = freg_op(i);
		}
		emit_inst(enc_r(0x53, rm, in->f7 | (in->fmt ? dbl : 0), rd, rs1, rs2));
		return true;
	}
	return false;
}

/* 两个寄存器 + 目标的伪分支: swap表示交换两个操作数 (bgt a,b = blt b,a) */
static void pseudo_branch2(const char *nm, int f3, bool swap)
{
	if (!expect_ops(nm, 3)) return;
	int a = reg_op(0), b = reg_op(1);
	int64_t off = target_op(2, 13);
	emit_inst(swap ? enc_b(f3, b, a, off) : enc_b(f3, a, b, off));
}

/* 和零比较的伪分支: zero_first表示零是第一个操作数 (blez a = bge zero,a) */
static void pseudo_branchz(const char *nm, int f3, bool zero_first)
{
	if (!expect_ops(nm, 2)) return;
	int a = reg_op(0);
	int64_t off = target_op(1, 13);
	emit_inst(zero_first ? enc_b(f3, 0, a, off) : enc_b(f3, a, 0, off));
}

static void assemble_inst(char *name, char *args)
{
	if (!split_operands(args)) {
		line_failed = true;
		return;
	}
	for (const Inst *in = insts; in->name; in++) {
		if (seq(in->name, name)) {
			assemble_table_inst(in);
			return;
		}
	}

	if (assemble_float_inst(name))
		return;

	/* jal / jalr 有多种写法, 单独处理 */
	if (seq(name, "jal")) {
		if (nops == 1) {
			emit_inst(enc_j(1, target_op(0, 21)));
		} else {
			if (!expect_ops(name, 2)) return;
			int rd = reg_op(0);
			emit_inst(enc_j(rd, target_op(1, 21)));
		}
		return;
	}
	if (seq(name, "jalr")) {
		if (nops == 1) {                         // jalr rs
			emit_inst(enc_i(0x67, 0, 1, reg_op(0), 0));
		} else if (nops == 2) {                  // jalr rd, off(rs)
			int rd = reg_op(0), base;
			int64_t off;
			mem_op(1, &off, &base);
			check_imm12(off);
			emit_inst(enc_i(0x67, 0, rd, base, off));
		} else {                                 // jalr rd, rs, imm
			if (!expect_ops(name, 3)) return;
			int rd = reg_op(0), rs = reg_op(1);
			int64_t imm = imm_op(2);
			check_imm12(imm);
			emit_inst(enc_i(0x67, 0, rd, rs, imm));
		}
		return;
	}

	/* 伪指令 */
	if (seq(name, "nop")) {
		if (!expect_ops(name, 0)) return;
		emit_inst(0x00000013);
	} else if (seq(name, "li")) {
		if (!expect_ops(name, 2)) return;
		int rd = reg_op(0);
		int64_t v = const_value(ops[1], "the immediate of li");
		if (!line_failed)
			emit_li(rd, v);
	} else if (seq(name, "la") || seq(name, "lla")) {
		if (!expect_ops(name, 2)) return;
		emit_pcrel_pair(reg_op(0), ops[1], 0x13, 0, reg_op(0));
	} else if (seq(name, "call")) {
		if (!expect_ops(name, 1)) return;
		emit_pcrel_pair(1, ops[0], 0x67, 0, 1);     // auipc ra; jalr ra, lo(ra)
	} else if (seq(name, "tail")) {
		if (!expect_ops(name, 1)) return;
		emit_pcrel_pair(6, ops[0], 0x67, 0, 0);     // auipc t1; jalr zero, lo(t1)
	} else if (seq(name, "mv")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x13, 0, reg_op(0), reg_op(1), 0));
	} else if (seq(name, "not")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x13, 4, reg_op(0), reg_op(1), -1));
	} else if (seq(name, "neg")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_r(0x33, 0, 0x20, reg_op(0), 0, reg_op(1)));
	} else if (seq(name, "negw")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_r(0x3b, 0, 0x20, reg_op(0), 0, reg_op(1)));
	} else if (seq(name, "sext.w")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x1b, 0, reg_op(0), reg_op(1), 0));
	} else if (seq(name, "seqz")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x13, 3, reg_op(0), reg_op(1), 1));
	} else if (seq(name, "snez")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_r(0x33, 3, 0, reg_op(0), 0, reg_op(1)));
	} else if (seq(name, "sltz")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_r(0x33, 2, 0, reg_op(0), reg_op(1), 0));
	} else if (seq(name, "sgtz")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_r(0x33, 2, 0, reg_op(0), 0, reg_op(1)));
	} else if (seq(name, "beqz")) {
		pseudo_branchz(name, 0, false);
	} else if (seq(name, "bnez")) {
		pseudo_branchz(name, 1, false);
	} else if (seq(name, "blez")) {
		pseudo_branchz(name, 5, true);
	} else if (seq(name, "bgez")) {
		pseudo_branchz(name, 5, false);
	} else if (seq(name, "bltz")) {
		pseudo_branchz(name, 4, false);
	} else if (seq(name, "bgtz")) {
		pseudo_branchz(name, 4, true);
	} else if (seq(name, "bgt")) {
		pseudo_branch2(name, 4, true);
	} else if (seq(name, "ble")) {
		pseudo_branch2(name, 5, true);
	} else if (seq(name, "bgtu")) {
		pseudo_branch2(name, 6, true);
	} else if (seq(name, "bleu")) {
		pseudo_branch2(name, 7, true);
	} else if (seq(name, "j")) {
		if (!expect_ops(name, 1)) return;
		emit_inst(enc_j(0, target_op(0, 21)));
	} else if (seq(name, "jr")) {
		if (!expect_ops(name, 1)) return;
		emit_inst(enc_i(0x67, 0, 0, reg_op(0), 0));
	} else if (seq(name, "ret")) {
		if (!expect_ops(name, 0)) return;
		emit_inst(enc_i(0x67, 0, 0, 1, 0));
	} else if (seq(name, "csrr")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x73, 2, reg_op(0), 0, csr_op(1)));
	} else if (seq(name, "csrw")) {
		if (!expect_ops(name, 2)) return;
		emit_inst(enc_i(0x73, 1, 0, reg_op(1), csr_op(0)));
	} else if (seq(name, "rdtime") || seq(name, "rdcycle") || seq(name, "rdinstret")) {
		if (!expect_ops(name, 1)) return;
		int csr = seq(name, "rdcycle") ? 0xc00 : seq(name, "rdtime") ? 0xc01 : 0xc02;
		emit_inst(enc_i(0x73, 2, reg_op(0), 0, csr));
	} else {
		FAIL("unknown instruction '%s'", name);
	}
}

/* ---------------- 伪指令 (以'.'开头) ---------------- */

/* 解析带转义的字符串字面量, 返回解码后的字节数 */
static int parse_string(char *s, Buf *out)
{
	s = skip_space(s);
	if (*s != '"')
		FAILV(-1, "expected a string literal");
	s++;
	int n = 0;
	while (*s && *s != '"') {
		char c = *s++;
		if (c == '\\') {
			c = *s++;
			switch (c) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'a': c = '\a'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'v': c = '\v'; break;
			case 'e': c = 27; break;
			case 'x': {
				int v = 0;
				while (1) {
					char h = *s;
					int d = (h >= '0' && h <= '9') ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10 :
						(h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
					if (d < 0)
						break;
					v = v * 16 + d;
					s++;
				}
				c = (char)v;
				break;
			}
			default:
				if (c >= '0' && c <= '7') {
					int v = c - '0';
					for (int i = 0; i < 2 && *s >= '0' && *s <= '7'; i++)
						v = v * 8 + (*s++ - '0');
					c = (char)v;
				}
				break;
			}
		}
		buf_putc(out, c);
		n++;
	}
	if (*s != '"')
		FAILV(-1, "unterminated string");
	s = skip_space(s + 1);
	if (*s)
		FAILV(-1, "junk after string: '%s'", s);
	return n;
}

static void set_section(const char *name)
{
	if (starts_with(name, ".text"))
		cur_sec = SEC_TEXT;
	else if (starts_with(name, ".rodata") || starts_with(name, ".srodata"))
		cur_sec = SEC_RODATA;
	else if (starts_with(name, ".data") || starts_with(name, ".sdata"))
		cur_sec = SEC_DATA;
	else if (starts_with(name, ".bss") || starts_with(name, ".sbss"))
		cur_sec = SEC_BSS;
	else
		FAIL("unknown section '%s'", name);
}

static void assemble_directive(char *name, char *args)
{
	if (seq(name, ".text") || seq(name, ".data") || seq(name, ".bss") || seq(name, ".rodata")) {
		set_section(name);
		return;
	}
	if (seq(name, ".section")) {
		char *a = trim(args);
		char *comma = schr(a, ',');
		if (comma)
			*comma = '\0';
		set_section(trim(a));
		return;
	}
	if (seq(name, ".globl") || seq(name, ".global") || seq(name, ".local") || seq(name, ".type") ||
	    seq(name, ".size") || seq(name, ".ident") || seq(name, ".option") ||
	    seq(name, ".attribute") || seq(name, ".weak") || seq(name, ".hidden") ||
	    seq(name, ".cfi_startproc") || seq(name, ".cfi_endproc"))
		return;   /* 没有链接器, 所有符号本来就是全局可见的 */
	if (seq(name, ".file")) {
		/* .file 1 "name": 记下C源文件名 (只有一个参数的旧形式忽略) */
		char *q = schr(args, '"');
		if (q && q != args && srchr(q, '"') > q)
			src_file = xstrndup(q + 1, srchr(q, '"') - q - 1);
		return;
	}
	if (seq(name, ".loc")) {
		/* .loc 文件号 行号 [列号] */
		char *p = trim(args);
		while (*p && *p != ' ' && *p != '\t')
			p++;
		src_line = (int)const_value(p, "line number");
		return;
	}

	if (seq(name, ".align") || seq(name, ".p2align")) {
		int64_t n = const_value(args, "alignment");
		if (!line_failed) {
			if (n < 0 || n > 12)
				FAIL("bad alignment %ld", (long)n);
			do_align((uint64_t)1 << n);
		}
		return;
	}
	if (seq(name, ".balign")) {
		int64_t n = const_value(args, "alignment");
		if (!line_failed)
			do_align((uint64_t)n);
		return;
	}
	if (seq(name, ".zero") || seq(name, ".space") || seq(name, ".skip")) {
		if (!split_operands(args) || nops < 1) {
			line_failed = true;
			return;
		}
		int64_t n = const_value(ops[0], "size");
		int64_t fill = nops > 1 ? const_value(ops[1], "fill value") : 0;
		if (line_failed)
			return;
		if (n < 0)
			FAIL("negative size");
		if (cur_sec == SEC_BSS && fill == 0) {
			sec_off[cur_sec] += n;
			return;
		}
		for (int64_t i = 0; i < n && !line_failed; i++)
			emit_int(fill, 1);
		return;
	}
	int size = seq(name, ".byte") ? 1 : (seq(name, ".half") || seq(name, ".short") || seq(name, ".2byte")) ? 2 :
		(seq(name, ".word") || seq(name, ".long") || seq(name, ".4byte")) ? 4 :
		(seq(name, ".dword") || seq(name, ".quad") || seq(name, ".8byte")) ? 8 : 0;
	if (size) {
		if (!split_operands(args)) {
			line_failed = true;
			return;
		}
		for (int i = 0; i < nops && !line_failed; i++) {
			Val v = eval_expr(ops[i]);
			emit_int((uint64_t)v.v, size);
		}
		return;
	}
	if (seq(name, ".string") || seq(name, ".asciz") || seq(name, ".ascii")) {
		Buf b = {0};
		if (!split_operands(args)) {
			line_failed = true;
			return;
		}
		for (int i = 0; i < nops && !line_failed; i++) {
			b.len = 0;
			if (parse_string(ops[i], &b) < 0)
				return;
			emit_bytes(b.data, b.len);
			if (!seq(name, ".ascii"))
				emit_int(0, 1);
		}
		return;
	}
	if (seq(name, ".equ") || seq(name, ".set")) {
		if (!split_operands(args) || nops != 2)
			FAIL("usage: %s name, value", name);
		Sym *s = get_sym(ops[0], (int)slen(ops[0]));
		if (pass == 1) {
			if (s->defined || (s->is_equ && seq(name, ".equ")))
				FAIL("symbol '%s' is already defined", s->name);
			s->is_equ = true;
			s->equ_expr = xstrdup(ops[1]);
			s->file = cur_file;
			s->line = cur_line;
		}
		return;
	}
	FAIL("unknown directive '%s'", name);
}

/* ---------------- 逐行处理 ---------------- */

/* 去掉注释: '#' 或 "//" 到行尾 (字符串和字符常量里的除外) */
static void strip_comment(char *s)
{
	bool in_str = false;
	for (char *p = s; *p; p++) {
		if (in_str) {
			if (*p == '\\' && p[1])
				p++;
			else if (*p == '"')
				in_str = false;
		} else if (*p == '"') {
			in_str = true;
		} else if (*p == '\'' && p[1]) {
			p += (p[1] == '\\') ? 2 : 1;
			if (*p && p[1] == '\'')
				p++;
		} else if (*p == '#' || (*p == '/' && p[1] == '/')) {
			*p = '\0';
			return;
		}
	}
}

static void assemble_line(char *line)
{
	line_failed = false;
	strip_comment(line);
	char *p = skip_space(line);

	/* 标签 (可以有多个): name: 或 数字: */
	while (1) {
		char *q = p;
		if (*q >= '0' && *q <= '9') {
			int n = 0;
			while (*q >= '0' && *q <= '9')
				n = n * 10 + (*q++ - '0');
			if (*q == ':') {
				define_numlabel(n);
				p = skip_space(q + 1);
				continue;
			}
			break;
		}
		if (!is_ident_start(*q))
			break;
		while (is_ident_char(*q))
			q++;
		char *r = skip_space(q);
		if (*r != ':')
			break;
		define_label(p, (int)(q - p));
		if (line_failed)
			return;
		p = skip_space(r + 1);
	}
	if (*p == '\0')
		return;

	/* 助记符或伪指令名 */
	char *name = p;
	while (*p && !is_space(*p))
		p++;
	char *args = p;
	if (*p) {
		*p = '\0';
		args = p + 1;
	}
	/* 助记符不区分大小写 */
	for (char *c = name; *c; c++)
		if (*c >= 'A' && *c <= 'Z')
			*c += 'a' - 'A';

	if (name[0] == '.')
		assemble_directive(name, args);
	else
		assemble_inst(name, args);
}

static void run_pass(AsmInput *inputs, int n)
{
	for (int i = 0; i < NSEC; i++)
		sec_off[i] = 0;
	for (int i = 0; i < numlabels.capacity; i++) {
		HashEntry *e = &numlabels.buckets[i];
		if (e->key && e->key != (void *)-1)
			((NumLabel *)e->val)->count = 0;
	}
	for (int f = 0; f < n; f++) {
		cur_file = inputs[f].name;
		src_file = NULL;
		src_line = 0;
		cur_sec = SEC_TEXT;   /* 每个文件开始时都在.text */
		char *text = xstrdup(inputs[f].text);
		int line_no = 1;
		char *line = text;
		while (line) {
			char *nl = schr(line, '\n');
			if (nl)
				*nl = '\0';
			/* 允许用';'在一行里写多条语句 (字符串里的除外, 编译器不会生成这种情况) */
			cur_line = line_no;
			assemble_line(line);
			line = nl ? nl + 1 : NULL;
			line_no++;
		}
		if (nerrors)
			return;
	}
}

bool assemble(AsmInput *inputs, int n, AsmImage *img)
{
	mzero(img, sizeof(*img));
	out_text = &img->text;
	out_data = &img->data;
	out_rodata = (Buf){0};

	pass = 1;
	run_pass(inputs, n);
	if (nerrors)
		return false;
	for (int i = 0; i < NSEC; i++)
		sec_size[i] = sec_off[i];

	/* 布局: 代码段从0x1000开始; 数据段从下一页开始; bss紧跟数据段 (16字节对齐) */
	sec_base[SEC_TEXT] = TEXT_BASE;
	sec_base[SEC_RODATA] = (TEXT_BASE + sec_size[SEC_TEXT] + 15) & ~(uint64_t)15;
	sec_base[SEC_DATA] = (sec_base[SEC_RODATA] + sec_size[SEC_RODATA] + 4095) & ~(uint64_t)4095;
	sec_base[SEC_BSS] = (sec_base[SEC_DATA] + sec_size[SEC_DATA] + 15) & ~(uint64_t)15;

	pass = 2;
	run_pass(inputs, n);
	if (nerrors)
		return false;
	for (int i = 0; i < NSEC; i++)
		if (sec_off[i] != sec_size[i])
			fatal("internal assembler error: section %s changed size between passes", sec_names[i]);

	/* 只读数据接到代码后面 */
	while (out_rodata.len && img->text.len < sec_base[SEC_RODATA] - sec_base[SEC_TEXT])
		buf_putc(&img->text, 0);
	buf_write(&img->text, out_rodata.data, out_rodata.len);
	img->text_addr = sec_base[SEC_TEXT];
	img->data_addr = sec_base[SEC_DATA];
	img->bss_addr = sec_base[SEC_BSS];
	img->bss_size = sec_size[SEC_BSS];

	/* 入口: _start (crt0.s提供), 没有就用main */
	Sym *entry = hashmap_get(&syms, "_start");
	if (!entry || !entry->defined)
		entry = hashmap_get(&syms, "main");
	if (!entry || !entry->defined) {
		eprintf("gcc: error: no entry point (_start or main is not defined)\n");
		return false;
	}
	if (entry->sec != SEC_TEXT) {
		eprintf("gcc: error: entry point '%s' is not in .text\n", entry->name);
		return false;
	}
	img->entry = sec_base[SEC_TEXT] + entry->off;
	img->nsyms = syms.used;
	return true;
}

/* 给elf.c生成符号表用: 遍历所有已定义的标签 */
int asm_symbols(char ***names, uint64_t **addrs, int **secs)
{
	int n = 0;
	for (int i = 0; i < syms.capacity; i++) {
		HashEntry *e = &syms.buckets[i];
		if (e->key && e->key != (void *)-1 && ((Sym *)e->val)->defined)
			n++;
	}
	*names = xalloc(sizeof(char *) * (n + 1));
	*addrs = xalloc(sizeof(uint64_t) * (n + 1));
	*secs = xalloc(sizeof(int) * (n + 1));
	int k = 0;
	for (int i = 0; i < syms.capacity; i++) {
		HashEntry *e = &syms.buckets[i];
		if (!e->key || e->key == (void *)-1)
			continue;
		Sym *s = e->val;
		if (!s->defined)
			continue;
		(*names)[k] = s->name;
		(*addrs)[k] = sec_base[s->sec] + s->off;
		(*secs)[k] = s->sec;
		k++;
	}
	return n;
}
