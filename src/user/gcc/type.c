/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * type.c: 类型 —— 基本类型、派生类型 (指针/数组/函数), 以及给表达式结点标注类型
 *
 * 数据模型 (与RISC-V LP64一致, 和宿主机上的riscv64 gcc相同):
 *   char 1 (无符号, RISC-V的约定)  short 2  int 4  long 8  long long 8  指针 8  float 4  double 8
 */
#include "gcc.h"

Type *ty_void = &(Type){TY_VOID, 1, 1};
Type *ty_bool = &(Type){TY_BOOL, 1, 1};

Type *ty_char = &(Type){TY_CHAR, 1, 1, true};    // 普通char是无符号的
Type *ty_short = &(Type){TY_SHORT, 2, 2};
Type *ty_int = &(Type){TY_INT, 4, 4};
Type *ty_long = &(Type){TY_LONG, 8, 8};

Type *ty_schar = &(Type){TY_CHAR, 1, 1};
Type *ty_uchar = &(Type){TY_CHAR, 1, 1, true};
Type *ty_ushort = &(Type){TY_SHORT, 2, 2, true};
Type *ty_uint = &(Type){TY_INT, 4, 4, true};
Type *ty_ulong = &(Type){TY_LONG, 8, 8, true};

Type *ty_float = &(Type){TY_FLOAT, 4, 4};
Type *ty_double = &(Type){TY_DOUBLE, 8, 8};

static Type *new_type(TypeKind kind, int size, int align)
{
	Type *ty = xalloc(sizeof(Type));
	ty->kind = kind;
	ty->size = size;
	ty->align = align;
	return ty;
}

bool is_integer(Type *ty)
{
	TypeKind k = ty->kind;
	return k == TY_BOOL || k == TY_CHAR || k == TY_SHORT || k == TY_INT || k == TY_LONG || k == TY_ENUM;
}

bool is_flonum(Type *ty)
{
	return ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE;
}

bool is_numeric(Type *ty)
{
	return is_integer(ty) || is_flonum(ty);
}

bool is_struct(Type *ty)
{
	return ty->kind == TY_STRUCT || ty->kind == TY_UNION;
}

bool passed_by_ref(Type *ty)
{
	return is_struct(ty) && ty->size > 16;
}

bool is_scalar(Type *ty)
{
	return is_numeric(ty) || ty->kind == TY_PTR;
}

bool is_compatible(Type *t1, Type *t2)
{
	if (t1 == t2)
		return true;
	if (t1->origin)
		return is_compatible(t1->origin, t2);
	if (t2->origin)
		return is_compatible(t1, t2->origin);
	if (t1->kind != t2->kind)
		return false;
	switch (t1->kind) {
	case TY_CHAR:
	case TY_SHORT:
	case TY_INT:
	case TY_LONG:
		return t1->is_unsigned == t2->is_unsigned;
	case TY_FLOAT:
	case TY_DOUBLE:
		return true;
	case TY_PTR:
		return is_compatible(t1->base, t2->base);
	case TY_FUNC: {
		if (!is_compatible(t1->return_ty, t2->return_ty))
			return false;
		if (t1->is_variadic != t2->is_variadic)
			return false;
		Type *p1 = t1->params, *p2 = t2->params;
		for (; p1 && p2; p1 = p1->next, p2 = p2->next)
			if (!is_compatible(p1, p2))
				return false;
		return p1 == NULL && p2 == NULL;
	}
	case TY_ARRAY:
		if (!is_compatible(t1->base, t2->base))
			return false;
		return t1->array_len < 0 || t2->array_len < 0 || t1->array_len == t2->array_len;
	default:
		return false;
	}
}

Type *copy_type(Type *ty)
{
	Type *ret = xalloc(sizeof(Type));
	*ret = *ty;
	ret->origin = ty;
	return ret;
}

Type *pointer_to(Type *base)
{
	Type *ty = new_type(TY_PTR, 8, 8);
	ty->base = base;
	ty->is_unsigned = true;
	return ty;
}

Type *func_type(Type *return_ty)
{
	/* sizeof(函数)在GCC里是1 */
	Type *ty = new_type(TY_FUNC, 1, 1);
	ty->return_ty = return_ty;
	return ty;
}

Type *array_of(Type *base, int len)
{
	/* 长度未知的数组 (int a[]) 是不完整类型, 大小记为-1, 等初始化器确定长度后再换成完整类型 */
	Type *ty = new_type(TY_ARRAY, len < 0 ? -1 : base->size * len, base->align);
	ty->base = base;
	ty->array_len = len;
	return ty;
}

Type *enum_type(void)
{
	return new_type(TY_ENUM, 4, 4);
}

Type *struct_type(void)
{
	return new_type(TY_STRUCT, 0, 1);
}

int align_to(int n, int align)
{
	return (n + align - 1) / align * align;
}

/* 报错信息里显示的类型名 */
char *type_name(Type *ty)
{
	switch (ty->kind) {
	case TY_VOID: return "void";
	case TY_BOOL: return "_Bool";
	case TY_CHAR: return ty->is_unsigned ? "char" : "signed char";
	case TY_SHORT: return ty->is_unsigned ? "unsigned short" : "short";
	case TY_INT: return ty->is_unsigned ? "unsigned int" : "int";
	case TY_LONG: return ty->is_unsigned ? "unsigned long" : "long";
	case TY_FLOAT: return "float";
	case TY_DOUBLE: return "double";
	case TY_ENUM: return "enum";
	case TY_PTR: return format("%s *", type_name(ty->base));
	case TY_FUNC: return format("%s (*)(...)", type_name(ty->return_ty));
	case TY_ARRAY: return format("%s[%d]", type_name(ty->base), ty->array_len);
	case TY_STRUCT: return "struct";
	case TY_UNION: return "union";
	}
	return "?";
}

/*
	常用算术转换: 有一边是double就都转成double, 否则有一边是float就都转成float;
	都是整数时先做整数提升 (比int小的都变成int), 再取"更大"的类型;
	同样大小时无符号优先 (例如 int 和 unsigned int 运算得到 unsigned int)
*/
static Type *get_common_type(Type *ty1, Type *ty2)
{
	if (ty1->base)
		return pointer_to(ty1->base);
	if (ty1->kind == TY_DOUBLE || ty2->kind == TY_DOUBLE)
		return ty_double;
	if (ty1->kind == TY_FLOAT || ty2->kind == TY_FLOAT)
		return ty_float;
	if (ty1->size < 4)
		ty1 = ty_int;
	if (ty2->size < 4)
		ty2 = ty_int;
	if (ty1->size != ty2->size)
		return ty1->size < ty2->size ? ty2 : ty1;
	if (ty2->is_unsigned)
		return ty2;
	return ty1;
}

static void usual_arith_conv(Node **lhs, Node **rhs)
{
	Type *ty = get_common_type((*lhs)->ty, (*rhs)->ty);
	*lhs = new_cast(*lhs, ty);
	*rhs = new_cast(*rhs, ty);
}

static Type *int_promote(Type *ty)
{
	return ty->size < 4 || ty->kind == TY_BOOL || ty->kind == TY_ENUM ? ty_int : ty;
}

/* 取余、位运算和移位只能用于整数 */
static void require_integers(Node *node)
{
	if (is_flonum(node->lhs->ty) || (node->rhs && is_flonum(node->rhs->ty)))
		error_tok(node->tok, "invalid operands to '%.*s' (have '%s'%s%s)", node->tok->len, node->tok->loc,
			  type_name(node->lhs->ty), node->rhs ? " and " : "",
			  node->rhs ? format("'%s'", type_name(node->rhs->ty)) : "");
}

void add_type(Node *node)
{
	if (!node || node->ty)
		return;

	add_type(node->lhs);
	add_type(node->rhs);
	add_type(node->cond);
	add_type(node->then);
	add_type(node->els);
	add_type(node->init);
	add_type(node->inc);
	for (Node *n = node->body; n; n = n->next)
		add_type(n);
	for (Node *n = node->args; n; n = n->next)
		add_type(n);

	switch (node->kind) {
	case ND_NUM:
		node->ty = ty_int;
		return;
	case ND_ADD:
	case ND_SUB:
	case ND_MUL:
	case ND_DIV:
		usual_arith_conv(&node->lhs, &node->rhs);
		node->ty = node->lhs->ty;
		return;
	case ND_MOD:
	case ND_BITAND:
	case ND_BITOR:
	case ND_BITXOR:
		require_integers(node);
		usual_arith_conv(&node->lhs, &node->rhs);
		node->ty = node->lhs->ty;
		return;
	case ND_NEG: {
		Type *ty = get_common_type(ty_int, node->lhs->ty);
		node->lhs = new_cast(node->lhs, ty);
		node->ty = ty;
		return;
	}
	case ND_ASSIGN:
		if (node->lhs->ty->kind == TY_ARRAY)
			error_tok(node->lhs->tok, "assignment to an array is not allowed");
		if (node->lhs->ty->kind == TY_FUNC)
			error_tok(node->lhs->tok, "assignment to a function is not allowed");
		if (node->lhs->ty->kind != TY_STRUCT && node->lhs->ty->kind != TY_UNION)
			node->rhs = new_cast(node->rhs, node->lhs->ty);
		else if (!is_compatible(node->lhs->ty, node->rhs->ty) && node->lhs->ty->members != node->rhs->ty->members)
			error_tok(node->tok, "incompatible types in struct assignment");
		node->ty = node->lhs->ty;
		return;
	case ND_EQ:
	case ND_NE:
	case ND_LT:
	case ND_LE:
		usual_arith_conv(&node->lhs, &node->rhs);
		node->ty = ty_int;
		return;
	case ND_FUNCALL:
		node->ty = node->func_ty->return_ty;
		return;
	case ND_NOT:
	case ND_LOGOR:
	case ND_LOGAND:
		node->ty = ty_int;
		return;
	case ND_BITNOT:
	case ND_SHL:
	case ND_SHR:
		require_integers(node);
		/* 移位的结果类型只取决于左操作数 (提升之后) */
		node->lhs = new_cast(node->lhs, int_promote(node->lhs->ty));
		node->ty = node->lhs->ty;
		return;
	case ND_VAR:
		node->ty = node->var->ty;
		return;
	case ND_COND:
		if (node->then->ty->kind == TY_VOID || node->els->ty->kind == TY_VOID) {
			node->ty = ty_void;
		} else if (node->then->ty->kind == TY_STRUCT || node->then->ty->kind == TY_UNION) {
			node->ty = node->then->ty;
		} else if (node->then->ty->kind == TY_PTR || node->then->ty->kind == TY_ARRAY) {
			node->ty = pointer_to(node->then->ty->base);
		} else if (node->els->ty->kind == TY_PTR || node->els->ty->kind == TY_ARRAY) {
			node->ty = pointer_to(node->els->ty->base);
		} else {
			usual_arith_conv(&node->then, &node->els);
			node->ty = node->then->ty;
		}
		return;
	case ND_COMMA:
		node->ty = node->rhs->ty;
		return;
	case ND_MEMBER:
		node->ty = node->member->ty;
		return;
	case ND_ADDR: {
		Type *ty = node->lhs->ty;
		if (ty->kind == TY_ARRAY)
			node->ty = pointer_to(ty->base);
		else
			node->ty = pointer_to(ty);
		return;
	}
	case ND_DEREF:
		if (!node->lhs->ty->base)
			error_tok(node->tok, "invalid pointer dereference (operand has type '%s')", type_name(node->lhs->ty));
		if (node->lhs->ty->base->kind == TY_VOID)
			error_tok(node->tok, "dereferencing a void pointer");
		node->ty = node->lhs->ty->base;
		return;
	case ND_VA_START:
		node->ty = pointer_to(ty_char);
		return;
	default:
		return;
	}
}
