/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * codegen.c: 由AST生成RISC-V汇编文本
 *
 * 采用"栈式"代码生成, 正确性容易保证, 生成的代码也容易读懂:
 *   - 表达式的结果总是放在 a0
 *   - 二元运算先算右边压栈, 再算左边, 弹出到 t1, 运算结果放回 a0
 *   - 只用 a0~a7 (传参)、t0~t6 (临时)、s0 (帧指针)、ra、sp
 *
 * 寄存器里的值始终保持"规范形式": 有符号类型符号扩展到64位, 无符号类型零扩展到64位;
 * 运算都用64位指令完成, 结果是32位类型时再规范化一次 (sext.w 或 清高32位)
 *
 * 栈帧 (s0 = 调用者的sp, 与GCC相同):
 *     s0+8*(i-8)    第i个参数 (i >= 8, 由调用者压栈)
 *     s0-8 ... s0-64 可变参数函数: a0~a7 保存在这里, 与栈上的参数正好连成一片, va_arg只需逐个往后取
 *     接着          ra、旧的s0
 *     再往下        局部变量
 */
#include "gcc.h"

static Buf *out;
static Chunk *cur_chunk;
static File *src_file;
static Obj *current_fn;
static int depth;        // 当前压栈的8字节个数 (调用函数时保证sp 16字节对齐)
static int label_count;
static int last_line;

static void emit(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	buf_putc(out, '\t');
	buf_vprintf(out, fmt, ap);
	buf_putc(out, '\n');
	va_end(ap);
}

static void emit_label(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	buf_vprintf(out, fmt, ap);
	buf_puts(out, ":\n");
	va_end(ap);
}

/* 输出一条引用了符号label的指令, 并记入当前块的引用列表 */
static void emit_ref(const char *fmt, char *label)
{
	vec_push(&cur_chunk->refs, label);
	emit(fmt, label);
}

static Chunk *new_chunk(Chunk **tail, char *label)
{
	Chunk *c = xalloc(sizeof(Chunk));
	c->label = label;
	(*tail)->next = c;
	*tail = c;
	cur_chunk = c;
	out = &c->text;
	return c;
}

static int count(void)
{
	return label_count++;
}

/* 在汇编里用注释标出对应的源码行, gcc -S 的输出更容易对照 */
static void emit_source_line(Token *tok)
{
	if (!tok || tok->file != src_file || tok->line_no == last_line || tok->origin)
		return;
	last_line = tok->line_no;
	char *p = tok->loc;
	while (p > tok->file->contents && p[-1] != '\n')
		p--;
	while (*p == ' ' || *p == '\t')
		p++;
	char *e = p;
	while (*e && *e != '\n' && e - p < 70)
		e++;
	buf_printf(out, "\t.loc 1 %d\n\t# %.*s\n", tok->line_no, (int)(e - p), p);
}

static void push(void)
{
	emit("addi sp, sp, -8");
	emit("sd a0, 0(sp)");
	depth++;
}

static void pop(const char *reg)
{
	emit("ld %s, 0(sp)", reg);
	emit("addi sp, sp, 8");
	depth--;
}

static bool fits12(long v)
{
	return v >= -2048 && v <= 2047;
}

/* reg = s0 + off */
static void addr_fp(const char *reg, long off)
{
	if (fits12(off)) {
		emit("addi %s, s0, %ld", reg, off);
	} else {
		emit("li t5, %ld", off);
		emit("add %s, s0, t5", reg);
	}
}

static void gen_expr(Node *node);
static bool gen_binary_imm(Node *node, bool u);
static void gen_stmt(Node *node);

/* 计算左值的地址, 放进a0 */
static void gen_addr(Node *node)
{
	switch (node->kind) {
	case ND_VAR:
		if (node->var->is_local)
			addr_fp("a0", node->var->offset);
		else
			emit_ref("la a0, %s", node->var->label);
		return;
	case ND_DEREF:
		gen_expr(node->lhs);
		return;
	case ND_COMMA:
		gen_expr(node->lhs);
		gen_addr(node->rhs);
		return;
	case ND_MEMBER:
		gen_addr(node->lhs);
		if (node->member->offset)
			emit("addi a0, a0, %d", node->member->offset);
		return;
	case ND_ASSIGN:
	case ND_COND:
	case ND_FUNCALL:
		if (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION) {
			gen_expr(node);
			return;
		}
		break;
	default:
		break;
	}
	error_tok(node->tok, "not an lvalue");
}

/* 从a0指向的地址读出ty类型的值 (数组、结构体、函数的"值"就是它们的地址) */
static void load(Type *ty)
{
	switch (ty->kind) {
	case TY_ARRAY:
	case TY_STRUCT:
	case TY_UNION:
	case TY_FUNC:
		return;
	default:
		break;
	}
	switch (ty->size) {
	case 1: emit(ty->is_unsigned || ty->kind == TY_BOOL ? "lbu a0, 0(a0)" : "lb a0, 0(a0)"); return;
	case 2: emit(ty->is_unsigned ? "lhu a0, 0(a0)" : "lh a0, 0(a0)"); return;
	case 4: emit(ty->is_unsigned ? "lwu a0, 0(a0)" : "lw a0, 0(a0)"); return;
	default: emit("ld a0, 0(a0)"); return;
	}
}

/* 把a0指向的size个字节复制到t1指向的地方 (结构体赋值、按值传递和返回) */
static void copy_bytes(int size)
{
	if (size <= 32) {
		for (int i = 0; i < size; i++) {
			emit("lb t0, %d(a0)", i);
			emit("sb t0, %d(t1)", i);
		}
		return;
	}
	emit("mv t2, a0");
	emit("mv t3, t1");
	emit("li t4, %d", size);
	emit_label("1");
	emit("lb t0, 0(t2)");
	emit("sb t0, 0(t3)");
	emit("addi t2, t2, 1");
	emit("addi t3, t3, 1");
	emit("addi t4, t4, -1");
	emit("bnez t4, 1b");
}

/* 把a0写到栈顶保存的地址里 (弹出到t1); 结构体的a0是源地址 */
static void store(Type *ty)
{
	pop("t1");
	if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
		copy_bytes(ty->size);
		return;
	}
	switch (ty->size) {
	case 1: emit("sb a0, 0(t1)"); return;
	case 2: emit("sh a0, 0(t1)"); return;
	case 4: emit("sw a0, 0(t1)"); return;
	default: emit("sd a0, 0(t1)"); return;
	}
}

/* ---------- 简单的窥孔优化: 局部/全局标量变量和常数不必经过"算地址、压栈、弹栈" ---------- */

static bool is_scalar_var(Node *node)
{
	if (node->kind != ND_VAR)
		return false;
	Type *ty = node->var->ty;
	if (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_FUNC)
		return false;
	return !node->var->is_local || fits12(node->var->offset);
}

/* 能否不借助栈、只用一条或两条指令把值放进t1 (不改变a0) */
static bool is_simple(Node *node)
{
	return node->kind == ND_NUM || is_scalar_var(node);
}

static const char *load_op(Type *ty)
{
	switch (ty->size) {
	case 1: return ty->is_unsigned || ty->kind == TY_BOOL ? "lbu" : "lb";
	case 2: return ty->is_unsigned ? "lhu" : "lh";
	case 4: return ty->is_unsigned ? "lwu" : "lw";
	default: return "ld";
	}
}

static const char *store_op(Type *ty)
{
	switch (ty->size) {
	case 1: return "sb";
	case 2: return "sh";
	case 4: return "sw";
	default: return "sd";
	}
}

/* 把简单的表达式(常数或标量变量)的值放进reg */
static void gen_simple(Node *node, const char *reg)
{
	if (node->kind == ND_NUM) {
		emit("li %s, %ld", reg, (long)node->val);
		return;
	}
	Obj *var = node->var;
	if (var->is_local) {
		emit("%s %s, %d(s0)", load_op(var->ty), reg, var->offset);
	} else {
		vec_push(&cur_chunk->refs, var->label);
		emit("la %s, %s", reg, var->label);
		emit("%s %s, 0(%s)", load_op(var->ty), reg, reg);
	}
}

/* 赋值的左边是标量变量时, 直接把a0存进去 */
static void store_var(Obj *var)
{
	if (var->is_local) {
		emit("%s a0, %d(s0)", store_op(var->ty), var->offset);
	} else {
		vec_push(&cur_chunk->refs, var->label);
		emit("la t1, %s", var->label);
		emit("%s a0, 0(t1)", store_op(var->ty));
	}
}

/* 把a0规范成ty类型的形式 (运算结果截断到32位等) */
static void normalize(Type *ty, const char *reg)
{
	if (ty->kind == TY_BOOL) {
		emit("snez %s, %s", reg, reg);
		return;
	}
	switch (ty->size) {
	case 1:
		if (ty->is_unsigned) {
			emit("andi %s, %s, 255", reg, reg);
		} else {
			emit("slli %s, %s, 56", reg, reg);
			emit("srai %s, %s, 56", reg, reg);
		}
		return;
	case 2:
		emit("slli %s, %s, 48", reg, reg);
		emit(ty->is_unsigned ? "srli %s, %s, 48" : "srai %s, %s, 48", reg, reg);
		return;
	case 4:
		if (ty->is_unsigned) {
			emit("slli %s, %s, 32", reg, reg);
			emit("srli %s, %s, 32", reg, reg);
		} else {
			emit("sext.w %s, %s", reg, reg);
		}
		return;
	default:
		return;
	}
}

/* 类型转换: 规范形式下, 很多转换什么也不用做 */
static void cast(Type *from, Type *to)
{
	if (to->kind == TY_VOID)
		return;
	if (to->kind == TY_BOOL) {
		if (from->kind != TY_BOOL)
			emit("snez a0, a0");
		return;
	}
	if (!is_scalar(to))
		return;
	if (from->kind == TY_ARRAY || from->kind == TY_FUNC || from->kind == TY_STRUCT || from->kind == TY_UNION)
		return;
	/* 转换成8字节类型: 值本来就是64位的规范形式, 数学值不变或按补码解释即可 */
	if (to->size == 8)
		return;
	bool from_unsigned = from->is_unsigned || from->kind == TY_BOOL;
	if (from->size < to->size && (from_unsigned || !to->is_unsigned))
		return;   /* 小类型扩展成大类型, 值不变 */
	if (from->size == to->size && from_unsigned == to->is_unsigned)
		return;
	normalize(to, "a0");
}

/* 条件为假时跳到label (用"条件分支越过无条件跳转", 不受条件分支±4KB范围的限制) */
static void branch_if_zero(const char *label)
{
	emit("bnez a0, 1f");
	emit("j %s", label);
	emit_label("1");
}

static void branch_if_nonzero(const char *label)
{
	emit("beqz a0, 1f");
	emit("j %s", label);
	emit_label("1");
}

static void gen_memzero(Obj *var)
{
	int size = var->ty->size;
	if (size <= 0)
		return;
	addr_fp("t0", var->offset);
	if (size <= 32) {
		for (int i = 0; i < size; i++)
			emit("sb zero, %d(t0)", i);
		return;
	}
	emit("li t1, %d", size);
	emit_label("1");
	emit("sb zero, 0(t0)");
	emit("addi t0, t0, 1");
	emit("addi t1, t1, -1");
	emit("bnez t1, 1b");
}

static bool returns_struct(Type *fn_ty)
{
	return fn_ty->return_ty->kind == TY_STRUCT || fn_ty->return_ty->kind == TY_UNION;
}

/* 寄存器/栈上的参数个数: 返回结构体的函数多一个隐藏的第0个参数 */
static int nparams(Obj *fn)
{
	int n = returns_struct(fn->ty) ? 1 : 0;
	for (Type *t = fn->ty->params; t; t = t->next)
		n++;
	return n;
}

static void gen_funcall(Node *node)
{
	/* node->var 是接收结构体返回值的临时变量, 它的地址作为隐藏的第0个参数 */
	int hidden = node->var ? 1 : 0;
	int nargs = (int)node->val + hidden;
	Node **args = xalloc(sizeof(Node *) * (nargs + 1));
	int i = hidden;
	for (Node *a = node->args; a; a = a->next)
		args[i++] = a;
	int nstack = nargs > 8 ? nargs - 8 : 0;

	/* 调用时sp要16字节对齐: 留在栈上的参数个数加上当前的压栈深度应为偶数 */
	int pad = (depth + nstack) % 2;
	if (pad) {
		emit("addi sp, sp, -8");
		depth++;
	}
	/* 从后往前求值并压栈, 第一个参数在栈顶 */
	for (int k = nargs - 1; k >= 0; k--) {
		if (k == 0 && hidden)
			addr_fp("a0", node->var->offset);
		else
			gen_expr(args[k]);
		push();
	}
	bool direct = node->lhs->kind == ND_VAR && node->lhs->var->ty->kind == TY_FUNC;
	if (!direct) {
		gen_expr(node->lhs);
		emit("mv t6, a0");
	}
	/* 前8个参数弹出到a0~a7, 其余的留在栈上 */
	int nreg = nargs < 8 ? nargs : 8;
	for (int k = 0; k < nreg; k++)
		pop(format("a%d", k));
	if (direct)
		emit_ref("call %s", node->lhs->var->label);
	else
		emit("jalr t6");
	if (nstack + pad) {
		emit("addi sp, sp, %d", 8 * (nstack + pad));
		depth -= nstack + pad;
	}
	/* 结构体返回值的"值"就是接收它的临时变量的地址 */
	if (hidden)
		addr_fp("a0", node->var->offset);
}

static void gen_expr(Node *node)
{
	switch (node->kind) {
	case ND_NULL_EXPR:
		return;
	case ND_NUM:
		emit("li a0, %ld", (long)node->val);
		return;
	case ND_NEG:
		gen_expr(node->lhs);
		emit("neg a0, a0");
		normalize(node->ty, "a0");
		return;
	case ND_VAR:
		if (is_scalar_var(node)) {
			gen_simple(node, "a0");
			return;
		}
		gen_addr(node);
		load(node->ty);
		return;
	case ND_MEMBER:
		gen_addr(node);
		load(node->ty);
		return;
	case ND_DEREF:
		gen_expr(node->lhs);
		load(node->ty);
		return;
	case ND_ADDR:
		gen_addr(node->lhs);
		return;
	case ND_ASSIGN:
		if (is_scalar_var(node->lhs)) {
			gen_expr(node->rhs);
			store_var(node->lhs->var);
			return;
		}
		gen_addr(node->lhs);
		push();
		gen_expr(node->rhs);
		store(node->ty);
		return;
	case ND_COMMA:
		gen_expr(node->lhs);
		gen_expr(node->rhs);
		return;
	case ND_CAST:
		gen_expr(node->lhs);
		cast(node->lhs->ty, node->ty);
		return;
	case ND_MEMZERO:
		gen_memzero(node->var);
		return;
	case ND_COND: {
		int c = count();
		gen_expr(node->cond);
		branch_if_zero(format(".L.else.%d", c));
		gen_expr(node->then);
		emit("j .L.end.%d", c);
		emit_label(".L.else.%d", c);
		gen_expr(node->els);
		emit_label(".L.end.%d", c);
		return;
	}
	case ND_NOT:
		gen_expr(node->lhs);
		emit("seqz a0, a0");
		return;
	case ND_BITNOT:
		gen_expr(node->lhs);
		emit("not a0, a0");
		normalize(node->ty, "a0");
		return;
	case ND_LOGAND: {
		int c = count();
		gen_expr(node->lhs);
		branch_if_zero(format(".L.false.%d", c));
		gen_expr(node->rhs);
		branch_if_zero(format(".L.false.%d", c));
		emit("li a0, 1");
		emit("j .L.end.%d", c);
		emit_label(".L.false.%d", c);
		emit("li a0, 0");
		emit_label(".L.end.%d", c);
		return;
	}
	case ND_LOGOR: {
		int c = count();
		gen_expr(node->lhs);
		branch_if_nonzero(format(".L.true.%d", c));
		gen_expr(node->rhs);
		branch_if_nonzero(format(".L.true.%d", c));
		emit("li a0, 0");
		emit("j .L.end.%d", c);
		emit_label(".L.true.%d", c);
		emit("li a0, 1");
		emit_label(".L.end.%d", c);
		return;
	}
	case ND_FUNCALL:
		gen_funcall(node);
		return;
	case ND_VA_START:
		addr_fp("a0", -64 + 8 * nparams(current_fn));
		return;
	default:
		break;
	}

	bool u = node->lhs->ty->is_unsigned;

	/* 右边是12位以内的常数: 用带立即数的指令 */
	if (node->rhs->kind == ND_NUM && fits12(node->rhs->val) && gen_binary_imm(node, u))
		return;

	/* 二元运算: 右边先算, 压栈; 再算左边; 右边弹出到t1 (右边是简单表达式时直接放进t1, 不用栈) */
	if (is_simple(node->rhs)) {
		gen_expr(node->lhs);
		gen_simple(node->rhs, "t1");
	} else {
		gen_expr(node->rhs);
		push();
		gen_expr(node->lhs);
		pop("t1");
	}

	switch (node->kind) {
	case ND_ADD:
		emit("add a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_SUB:
		emit("sub a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_MUL:
		emit("mul a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_DIV:
		emit(node->ty->is_unsigned ? "divu a0, a0, t1" : "div a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_MOD:
		emit(node->ty->is_unsigned ? "remu a0, a0, t1" : "rem a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_BITAND:
		emit("and a0, a0, t1");
		return;
	case ND_BITOR:
		emit("or a0, a0, t1");
		return;
	case ND_BITXOR:
		emit("xor a0, a0, t1");
		return;
	case ND_EQ:
		emit("xor a0, a0, t1");
		emit("seqz a0, a0");
		return;
	case ND_NE:
		emit("xor a0, a0, t1");
		emit("snez a0, a0");
		return;
	case ND_LT:
		emit(u ? "sltu a0, a0, t1" : "slt a0, a0, t1");
		return;
	case ND_LE:
		/* a <= b 就是 !(b < a) */
		emit(u ? "sltu a0, t1, a0" : "slt a0, t1, a0");
		emit("xori a0, a0, 1");
		return;
	case ND_SHL:
		emit("sll a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	case ND_SHR:
		emit(node->ty->is_unsigned ? "srl a0, a0, t1" : "sra a0, a0, t1");
		normalize(node->ty, "a0");
		return;
	default:
		break;
	}
	error_tok(node->tok, "internal error: invalid expression");
}

/* 右边是常数v的二元运算; 能处理返回true */
static bool gen_binary_imm(Node *node, bool u)
{
	long v = (long)node->rhs->val;
	const char *op = NULL;
	switch (node->kind) {
	case ND_ADD: op = "addi"; break;
	case ND_SUB:
		if (v == -2048)
			return false;
		op = "addi";
		v = -v;
		break;
	case ND_BITAND: op = "andi"; break;
	case ND_BITOR: op = "ori"; break;
	case ND_BITXOR: op = "xori"; break;
	case ND_SHL:
		if (v < 0 || v > 63)
			return false;
		op = "slli";
		break;
	case ND_SHR:
		if (v < 0 || v > 63)
			return false;
		op = node->ty->is_unsigned ? "srli" : "srai";
		break;
	case ND_LT:
		if (u && v < 0)
			return false;   /* sltiu的立即数会符号扩展 */
		op = u ? "sltiu" : "slti";
		break;
	case ND_EQ:
	case ND_NE:
		gen_expr(node->lhs);
		emit("xori a0, a0, %ld", v);
		emit(node->kind == ND_EQ ? "seqz a0, a0" : "snez a0, a0");
		return true;
	default:
		return false;
	}
	gen_expr(node->lhs);
	emit("%s a0, a0, %ld", op, v);
	/* 位运算和比较的结果已经是规范形式; 加减和移位可能超出32位类型的范围 */
	if (node->kind == ND_ADD || node->kind == ND_SUB || node->kind == ND_SHL || node->kind == ND_SHR)
		normalize(node->ty, "a0");
	return true;
}

/* switch中case的值要按条件表达式的类型来比较 */
static long case_value(long v, Type *ty)
{
	if (ty->size == 4)
		return ty->is_unsigned ? (long)(uint32_t)v : (long)(int32_t)v;
	if (ty->size == 2)
		return ty->is_unsigned ? (long)(uint16_t)v : (long)(int16_t)v;
	if (ty->size == 1)
		return ty->is_unsigned ? (long)(uint8_t)v : (long)(int8_t)v;
	return v;
}

static void gen_stmt(Node *node)
{
	emit_source_line(node->tok);
	switch (node->kind) {
	case ND_IF: {
		int c = count();
		gen_expr(node->cond);
		branch_if_zero(format(".L.else.%d", c));
		gen_stmt(node->then);
		emit("j .L.end.%d", c);
		emit_label(".L.else.%d", c);
		if (node->els)
			gen_stmt(node->els);
		emit_label(".L.end.%d", c);
		return;
	}
	case ND_FOR: {
		int c = count();
		if (node->init)
			gen_stmt(node->init);
		emit_label(".L.begin.%d", c);
		if (node->cond) {
			gen_expr(node->cond);
			branch_if_zero(node->brk_label);
		}
		gen_stmt(node->then);
		emit_label("%s", node->cont_label);
		if (node->inc)
			gen_expr(node->inc);
		emit("j .L.begin.%d", c);
		emit_label("%s", node->brk_label);
		return;
	}
	case ND_DO: {
		int c = count();
		emit_label(".L.begin.%d", c);
		gen_stmt(node->then);
		emit_label("%s", node->cont_label);
		gen_expr(node->cond);
		branch_if_nonzero(format(".L.begin.%d", c));
		emit_label("%s", node->brk_label);
		return;
	}
	case ND_SWITCH: {
		gen_expr(node->cond);
		Type *ty = node->cond->ty;
		for (Node *n = node->case_next; n; n = n->case_next) {
			long b = case_value(n->begin, ty);
			if (n->begin == n->end) {
				emit("li t0, %ld", b);
				emit("bne a0, t0, 1f");
			} else {
				emit("li t0, %ld", b);
				emit("sub t1, a0, t0");
				emit("li t0, %ld", (long)(n->end - n->begin));
				emit("bltu t0, t1, 1f");
			}
			emit("j %s", n->label);
			emit_label("1");
		}
		if (node->default_case)
			emit("j %s", node->default_case->label);
		emit("j %s", node->brk_label);
		gen_stmt(node->then);
		emit_label("%s", node->brk_label);
		return;
	}
	case ND_CASE:
		emit_label("%s", node->label);
		gen_stmt(node->lhs);
		return;
	case ND_BLOCK:
		for (Node *n = node->body; n; n = n->next)
			gen_stmt(n);
		return;
	case ND_GOTO:
		emit("j %s", node->unique_label);
		return;
	case ND_LABEL:
		emit_label("%s", node->unique_label);
		gen_stmt(node->lhs);
		return;
	case ND_RETURN:
		if (node->lhs)
			gen_expr(node->lhs);
		/* 返回结构体: 复制到调用者给的地址 (隐藏的第0个参数), 并把这个地址作为返回值 */
		if (node->lhs && returns_struct(current_fn->ty)) {
			emit("ld t1, %d(s0)", current_fn->params->offset);
			copy_bytes(current_fn->ty->return_ty->size);
			emit("mv a0, t1");
		}
		emit("j .L.return.%s", current_fn->label);
		return;
	case ND_EXPR_STMT:
		gen_expr(node->lhs);
		return;
	default:
		break;
	}
	error_tok(node->tok, "internal error: invalid statement");
}

/* 给局部变量分配栈上的位置 (相对s0的负偏移); 第8个以后的参数在调用者的栈上 (正偏移) */
static void assign_lvar_offsets(Obj *prog)
{
	for (Obj *fn = prog; fn; fn = fn->next) {
		if (!fn->is_function || !fn->body)
			continue;
		int n = nparams(fn);
		int base = 16 + (fn->ty->is_variadic ? 64 : 0);
		int bottom = base;
		/* fn->params按声明顺序排列 (函数体里的局部变量在fn->locals里排在形参前面, 所以不能按locals的位置判断) */
		Obj *first_stack_param = NULL;
		int i = 0;
		for (Obj *var = fn->params; var && i < n; var = var->next, i++) {
			if (i == 8)
				first_stack_param = var;
			if (i >= 8)
				var->offset = 8 * (i - 8);
		}
		for (Obj *var = fn->locals; var; var = var->next) {
			if (first_stack_param && var == first_stack_param)
				break;   /* 从这里开始是第8个及以后的形参, 已经分配在调用者的栈上 */
			int size = var->ty->size > 0 ? var->ty->size : 0;
			bottom += size;
			bottom = align_to(bottom, var->align > 0 ? var->align : 1);
			var->offset = -bottom;
		}
		fn->stack_size = align_to(bottom - base, 16);
	}
}

static void store_param(int reg, int offset, int size)
{
	const char *op = size == 1 ? "sb" : size == 2 ? "sh" : size == 4 ? "sw" : "sd";
	if (fits12(offset)) {
		emit("%s a%d, %d(s0)", op, reg, offset);
	} else {
		emit("li t5, %d", offset);
		emit("add t5, s0, t5");
		emit("%s a%d, 0(t5)", op, reg);
	}
}

static void emit_function(Obj *fn)
{
	int regsave = fn->ty->is_variadic ? 64 : 0;
	int frame = 16 + regsave;
	current_fn = fn;
	last_line = 0;

	buf_printf(out, "\n\t.text\n\t.globl %s\n", fn->label);
	emit_label("%s", fn->label);

	/* 序言: 保存ra和s0, s0 = 进入函数时的sp; 可变参数函数还要把a0~a7存到s0下面 */
	emit("addi sp, sp, -%d", frame);
	emit("sd ra, 8(sp)");
	emit("sd s0, 0(sp)");
	emit("addi s0, sp, %d", frame);
	if (regsave)
		for (int i = 0; i < 8; i++)
			emit("sd a%d, %d(s0)", i, -64 + 8 * i);
	if (fn->stack_size) {
		if (fits12(-fn->stack_size)) {
			emit("addi sp, sp, -%d", fn->stack_size);
		} else {
			emit("li t0, %d", fn->stack_size);
			emit("sub sp, sp, t0");
		}
	}

	/* 寄存器传来的参数存进各自的栈位置 */
	int i = 0;
	int n = nparams(fn);
	for (Obj *var = fn->params; var && i < n && i < 8; var = var->next, i++)
		store_param(i, var->offset, var->ty->size);

	gen_stmt(fn->body);
	if (depth != 0)
		error_tok(fn->tok ? fn->tok : fn->body->tok, "internal error: unbalanced stack in codegen");

	/* main没有return时返回0 (C99的规定) */
	if (seq(fn->name, "main"))
		emit("li a0, 0");

	/* 尾声 */
	emit_label(".L.return.%s", fn->label);
	emit("addi sp, s0, -%d", frame);
	emit("ld ra, 8(sp)");
	emit("ld s0, 0(sp)");
	emit("addi sp, sp, %d", frame);
	emit("ret");
}

static int log2_align(int a)
{
	int n = 0;
	while ((1 << n) < a)
		n++;
	return n;
}

static void emit_data(Obj *var)
{
	int align = var->align > 0 ? var->align : 1;
	int size = var->ty->size > 0 ? var->ty->size : 0;

	if (!var->init_data) {
		buf_printf(out, "\n\t.bss\n\t.align %d\n", log2_align(align));
		emit_label("%s", var->label);
		emit(".zero %d", size ? size : 1);
		return;
	}
	buf_printf(out, "\n\t%s\n\t.align %d\n", var->is_rodata ? ".section .rodata" : ".data", log2_align(align));
	emit_label("%s", var->label);
	Relocation *rel = var->rel;
	int pos = 0;
	while (pos < size) {
		if (rel && rel->offset == pos) {
			vec_push(&cur_chunk->refs, rel->label);
			if (rel->addend > 0)
				emit(".dword %s+%ld", rel->label, rel->addend);
			else if (rel->addend < 0)
				emit(".dword %s%ld", rel->label, rel->addend);
			else
				emit(".dword %s", rel->label);
			rel = rel->next;
			pos += 8;
			continue;
		}
		/* 一行最多16个字节, 遇到重定位就断开 */
		Buf line = {0};
		int k = 0;
		while (pos < size && k < 16 && !(rel && rel->offset == pos)) {
			buf_printf(&line, k ? ", %d" : "%d", (unsigned char)var->init_data[pos]);
			pos++;
			k++;
		}
		buf_putc(&line, '\0');
		emit(".byte %s", line.data);
	}
}

Chunk *codegen(Obj *prog, File *file)
{
	Chunk head = {0};
	Chunk *tail = &head;
	src_file = file;
	new_chunk(&tail, NULL);
	buf_printf(out, "# generated by Astra gcc from %s\n\t.file 1 \"%s\"\n", file->name, file->name);
	assign_lvar_offsets(prog);
	for (Obj *fn = prog; fn; fn = fn->next) {
		if (fn->is_function && fn->is_definition && fn->body) {
			new_chunk(&tail, fn->label);
			emit_function(fn);
		}
	}
	for (Obj *var = prog; var; var = var->next) {
		if (!var->is_function && var->is_definition) {
			new_chunk(&tail, var->label);
			emit_data(var);
		}
	}
	return head.next;
}

char *chunks_text(Chunk *c, bool all)
{
	Buf b = {0};
	for (; c; c = c->next)
		if (all || c->keep || !c->label)
			buf_write(&b, c->text.data, c->text.len);
	buf_putc(&b, '\0');
	return b.data;
}
