/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * parse.c: 递归下降语法分析 —— 把预处理之后的token序列变成抽象语法树(AST), 同时完成类型检查
 *
 * 文法概要 (C语言的一个较大的子集):
 *   program     = (typedef | 函数定义 | 全局变量 | _Static_assert)*
 *   declspec    = (void | _Bool | char | short | int | long | signed | unsigned
 *                 | float | double | struct-decl | union-decl | enum | typedef名
 *                 | typedef | static | extern | inline | const | volatile ...)+
 *   declarator  = "*"* ("(" declarator ")" | 标识符) type-suffix
 *   type-suffix = "(" 参数表 | "[" 常量表达式? "]" type-suffix | ε
 *   stmt        = return | if | switch | case | default | for | while | do | goto | break | continue
 *               | 标号: | { 语句块 } | 表达式语句
 *   expr        = assign ("," expr)?
 *   assign      = conditional (赋值运算符 assign)?
 *   conditional = logor ("?" expr ":" conditional)?
 *   ...         逐级: || && | ^ & 相等 关系 移位 加减 乘除 类型转换 一元 后缀 基本表达式
 *
 * 不支持: long double、_Complex、位域、变长数组、K&R风格函数定义
 */
#include "gcc.h"

/* 作用域中的一个名字: 变量/函数, typedef, 或枚举常量 */
typedef struct VarScope {
	Obj *var;
	Type *type_def;
	Type *enum_ty;
	int enum_val;
} VarScope;

/* 块作用域: 普通名字和struct/union/enum标签各一张表 */
typedef struct Scope {
	struct Scope *next;
	HashMap vars;
	HashMap tags;
} Scope;

/* 声明的存储类别等属性 */
typedef struct {
	bool is_typedef;
	bool is_static;
	bool is_extern;
	bool is_inline;
	int align;
} VarAttr;

/*
	初始值的树形表示: 例如 int x[2][3] = {{1,2,3},{4,5,6}} 有两层children
	结构体/数组每个元素一个child; 标量直接在expr里
*/
typedef struct Initializer {
	struct Initializer *next;
	Type *ty;
	Token *tok;
	bool is_flexible;      // 未知长度的数组, 由初始值决定长度
	Node *expr;
	struct Initializer **children;
	Member *mem;           // 联合: 被初始化的成员
} Initializer;

/* 局部变量初始化时, 指向被初始化元素的"路径" */
typedef struct InitDesg {
	struct InitDesg *next;
	int idx;
	Member *member;
	Obj *var;
} InitDesg;

static Obj *locals;          // 当前函数的局部变量
static Obj *globals;         // 当前文件的全局对象 (链表, 最后交给codegen)
static Scope *scope = &(Scope){0};
static Obj *current_fn;
static Node *gotos;          // 当前函数中的goto, 函数结束时解析到标号
static Node *labels;
static char *brk_label;
static char *cont_label;
static Node *current_switch;
static int file_id;          // 当前文件的编号, 给static符号生成唯一标签

static bool is_typename(Token *tok);
static Type *declspec(Token **rest, Token *tok, VarAttr *attr);
static Type *typename(Token **rest, Token *tok);
static Type *enum_specifier(Token **rest, Token *tok);
static Type *type_suffix(Token **rest, Token *tok, Type *ty);
static Type *declarator(Token **rest, Token *tok, Type *ty);
static Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr);
static void initializer2(Token **rest, Token *tok, Initializer *init);
static Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty);
static Node *lvar_initializer(Token **rest, Token *tok, Obj *var);
static void gvar_initializer(Token **rest, Token *tok, Obj *var);
static Node *compound_stmt(Token **rest, Token *tok);
static Node *stmt(Token **rest, Token *tok);
static Node *expr_stmt(Token **rest, Token *tok);
static Node *expr(Token **rest, Token *tok);
static int64_t eval(Node *node);
static int64_t eval2(Node *node, char ***label);
static int64_t eval_rval(Node *node, char ***label);
static double eval_double(Node *node);
static Node *assign(Token **rest, Token *tok);
static Node *logor(Token **rest, Token *tok);
static Node *conditional(Token **rest, Token *tok);
static Node *logand(Token **rest, Token *tok);
static Node *bitor(Token **rest, Token *tok);
static Node *bitxor(Token **rest, Token *tok);
static Node *bitand(Token **rest, Token *tok);
static Node *equality(Token **rest, Token *tok);
static Node *relational(Token **rest, Token *tok);
static Node *shift(Token **rest, Token *tok);
static Node *add(Token **rest, Token *tok);
static Node *new_add(Node *lhs, Node *rhs, Token *tok);
static Node *new_sub(Node *lhs, Node *rhs, Token *tok);
static Node *mul(Token **rest, Token *tok);
static Node *cast(Token **rest, Token *tok);
static Member *get_struct_member(Type *ty, Token *tok);
static Type *struct_decl(Token **rest, Token *tok);
static Type *union_decl(Token **rest, Token *tok);
static Node *postfix(Token **rest, Token *tok);
static Node *funcall(Token **rest, Token *tok, Node *node);
static Node *unary(Token **rest, Token *tok);
static Node *primary(Token **rest, Token *tok);
static Token *parse_typedef(Token *tok, Type *basety);
static bool is_function(Token *tok);
static Token *function(Token *tok, Type *basety, VarAttr *attr);
static Token *global_variable(Token *tok, Type *basety, VarAttr *attr);

/* 声明列表里两个声明符之间: 少了分号是最常见的错误, 报告时把分号也列出来 */
static Token *skip_decl_sep(Token *tok)
{
	if (!equal(tok, ","))
		error_tok(tok, "expected ',' or ';' before '%.*s'", tok->len, tok->loc);
	return tok->next;
}

static void enter_scope(void)
{
	Scope *sc = xalloc(sizeof(Scope));
	sc->next = scope;
	scope = sc;
}

static void leave_scope(void)
{
	scope = scope->next;
}

static VarScope *find_var(Token *tok)
{
	for (Scope *sc = scope; sc; sc = sc->next) {
		VarScope *sc2 = hashmap_get2(&sc->vars, tok->loc, tok->len);
		if (sc2)
			return sc2;
	}
	return NULL;
}

static Type *find_tag(Token *tok)
{
	for (Scope *sc = scope; sc; sc = sc->next) {
		Type *ty = hashmap_get2(&sc->tags, tok->loc, tok->len);
		if (ty)
			return ty;
	}
	return NULL;
}

static Node *new_node(NodeKind kind, Token *tok)
{
	Node *node = xalloc(sizeof(Node));
	node->kind = kind;
	node->tok = tok;
	return node;
}

static Node *new_binary(NodeKind kind, Node *lhs, Node *rhs, Token *tok)
{
	Node *node = new_node(kind, tok);
	node->lhs = lhs;
	node->rhs = rhs;
	return node;
}

static Node *new_unary(NodeKind kind, Node *expr, Token *tok)
{
	Node *node = new_node(kind, tok);
	node->lhs = expr;
	return node;
}

static Node *new_num(int64_t val, Token *tok)
{
	Node *node = new_node(ND_NUM, tok);
	node->val = val;
	return node;
}

static Node *new_long(int64_t val, Token *tok)
{
	Node *node = new_node(ND_NUM, tok);
	node->val = val;
	node->ty = ty_long;
	return node;
}

static Node *new_ulong(int64_t val, Token *tok)
{
	Node *node = new_node(ND_NUM, tok);
	node->val = val;
	node->ty = ty_ulong;
	return node;
}

static Node *new_var_node(Obj *var, Token *tok)
{
	Node *node = new_node(ND_VAR, tok);
	node->var = var;
	return node;
}

Node *new_cast(Node *expr, Type *ty)
{
	add_type(expr);
	/* 浮点数只能与数值类型互相转换 */
	if (ty->kind != TY_VOID && ((is_flonum(expr->ty) && !is_numeric(ty)) || (is_flonum(ty) && !is_numeric(expr->ty))))
		error_tok(expr->tok, "cannot convert '%s' to '%s'", type_name(expr->ty), type_name(ty));
	Node *node = xalloc(sizeof(Node));
	node->kind = ND_CAST;
	node->tok = expr->tok;
	node->lhs = expr;
	node->ty = copy_type(ty);
	return node;
}

static VarScope *push_scope(char *name)
{
	VarScope *sc = xalloc(sizeof(VarScope));
	hashmap_put(&scope->vars, name, sc);
	return sc;
}

static Initializer *new_initializer(Type *ty, bool is_flexible)
{
	Initializer *init = xalloc(sizeof(Initializer));
	init->ty = ty;
	if (ty->kind == TY_ARRAY) {
		if (is_flexible && ty->size < 0) {
			init->is_flexible = true;
			return init;
		}
		init->children = xalloc(sizeof(Initializer *) * (ty->array_len > 0 ? ty->array_len : 1));
		for (int i = 0; i < ty->array_len; i++)
			init->children[i] = new_initializer(ty->base, false);
		return init;
	}
	if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
		int len = 0;
		for (Member *mem = ty->members; mem; mem = mem->next)
			len++;
		init->children = xalloc(sizeof(Initializer *) * (len ? len : 1));
		for (Member *mem = ty->members; mem; mem = mem->next) {
			if (is_flexible && ty->is_flexible && !mem->next) {
				Initializer *child = xalloc(sizeof(Initializer));
				child->ty = mem->ty;
				child->is_flexible = true;
				init->children[mem->idx] = child;
			} else {
				init->children[mem->idx] = new_initializer(mem->ty, false);
			}
		}
		return init;
	}
	return init;
}

static Obj *new_var(char *name, Type *ty)
{
	Obj *var = xalloc(sizeof(Obj));
	var->name = name;
	var->ty = ty;
	var->align = ty->align;
	push_scope(name)->var = var;
	return var;
}

static Obj *new_lvar(char *name, Type *ty)
{
	Obj *var = new_var(name, ty);
	var->is_local = true;
	var->next = locals;
	locals = var;
	return var;
}

static Obj *new_gvar(char *name, Type *ty)
{
	Obj *var = new_var(name, ty);
	var->label = name;
	var->next = globals;
	var->is_static = true;
	var->is_definition = true;
	globals = var;
	return var;
}

static int unique_id;

static char *new_unique_name(void)
{
	return format(".L..%d", unique_id++);
}

static Obj *new_anon_gvar(Type *ty)
{
	return new_gvar(new_unique_name(), ty);
}

static Obj *new_string_literal(char *p, Type *ty)
{
	Obj *var = new_anon_gvar(ty);
	var->init_data = p;
	var->is_rodata = true;
	return var;
}

static char *get_ident(Token *tok)
{
	if (tok->kind != TK_IDENT)
		error_tok(tok, "expected an identifier");
	return xstrndup(tok->loc, tok->len);
}

static Type *find_typedef(Token *tok)
{
	if (tok->kind == TK_IDENT) {
		VarScope *sc = find_var(tok);
		if (sc)
			return sc->type_def;
	}
	return NULL;
}

static void push_tag_scope(Token *tok, Type *ty)
{
	hashmap_put2(&scope->tags, tok->loc, tok->len, ty);
}

/* 跳过 __attribute__((...)): 不支持任何属性, 直接忽略 */
static Token *skip_attribute(Token *tok)
{
	while (equal(tok, "__attribute__")) {
		tok = skip(tok->next, "(");
		int depth = 1;
		while (depth > 0) {
			if (tok->kind == TK_EOF)
				error_tok(tok, "unterminated __attribute__");
			if (equal(tok, "("))
				depth++;
			else if (equal(tok, ")"))
				depth--;
			tok = tok->next;
		}
	}
	return tok;
}

/*
	declspec: 解析类型说明符
	用计数的方法组合 "unsigned long int" 这样的写法: 每个关键字加上不同的权值, 合法的组合对应确定的和
*/
static Type *declspec(Token **rest, Token *tok, VarAttr *attr)
{
	enum {
		VOID = 1 << 0,
		BOOL = 1 << 2,
		CHAR = 1 << 4,
		SHORT = 1 << 6,
		INT = 1 << 8,
		LONG = 1 << 10,
		OTHER = 1 << 12,
		SIGNED = 1 << 13,
		UNSIGNED = 1 << 14,
		FLOAT = 1 << 16,
		DOUBLE = 1 << 18,
	};
	Type *ty = ty_int;
	int counter = 0;
	Token *start = tok;

	while (is_typename(tok)) {
		tok = skip_attribute(tok);
		if (!is_typename(tok))
			break;
		/* 存储类别 */
		if (equal(tok, "typedef") || equal(tok, "static") || equal(tok, "extern") || equal(tok, "inline") ||
		    equal(tok, "__inline") || equal(tok, "__inline__") || equal(tok, "_Noreturn")) {
			if (!attr)
				error_tok(tok, "storage class specifier is not allowed in this context");
			if (equal(tok, "typedef"))
				attr->is_typedef = true;
			else if (equal(tok, "static"))
				attr->is_static = true;
			else if (equal(tok, "extern"))
				attr->is_extern = true;
			else if (!equal(tok, "_Noreturn"))
				attr->is_inline = true;
			if (attr->is_typedef && (attr->is_static || attr->is_extern))
				error_tok(tok, "typedef may not be used together with static or extern");
			tok = tok->next;
			continue;
		}
		/* 被忽略的限定符 */
		if (equal(tok, "const") || equal(tok, "volatile") || equal(tok, "auto") || equal(tok, "register") ||
		    equal(tok, "restrict") || equal(tok, "__restrict") || equal(tok, "__restrict__")) {
			tok = tok->next;
			continue;
		}
		if (equal(tok, "_Alignas")) {
			if (!attr)
				error_tok(tok, "_Alignas is not allowed in this context");
			tok = skip(tok->next, "(");
			if (is_typename(tok))
				attr->align = typename(&tok, tok)->align;
			else
				attr->align = (int)const_expr(&tok, tok);
			tok = skip(tok, ")");
			continue;
		}
		if (equal(tok, "_Complex"))
			error_tok(tok, "'_Complex' is not supported");

		/* 用户定义的类型 */
		Type *ty2 = find_typedef(tok);
		if (equal(tok, "struct") || equal(tok, "union") || equal(tok, "enum") || ty2) {
			if (counter)
				break;
			if (equal(tok, "struct"))
				ty = struct_decl(&tok, tok->next);
			else if (equal(tok, "union"))
				ty = union_decl(&tok, tok->next);
			else if (equal(tok, "enum"))
				ty = enum_specifier(&tok, tok->next);
			else {
				ty = ty2;
				tok = tok->next;
			}
			counter += OTHER;
			continue;
		}

		/* 内建类型 */
		if (equal(tok, "void"))
			counter += VOID;
		else if (equal(tok, "_Bool"))
			counter += BOOL;
		else if (equal(tok, "char"))
			counter += CHAR;
		else if (equal(tok, "short"))
			counter += SHORT;
		else if (equal(tok, "int"))
			counter += INT;
		else if (equal(tok, "long"))
			counter += LONG;
		else if (equal(tok, "float"))
			counter += FLOAT;
		else if (equal(tok, "double"))
			counter += DOUBLE;
		else if (equal(tok, "signed"))
			counter |= SIGNED;
		else if (equal(tok, "unsigned"))
			counter |= UNSIGNED;
		else
			error_tok(tok, "internal error: unknown type keyword");

		switch (counter) {
		case VOID: ty = ty_void; break;
		case BOOL: ty = ty_bool; break;
		case CHAR: ty = ty_char; break;
		case SIGNED + CHAR: ty = ty_schar; break;
		case UNSIGNED + CHAR: ty = ty_uchar; break;
		case SHORT:
		case SHORT + INT:
		case SIGNED + SHORT:
		case SIGNED + SHORT + INT:
			ty = ty_short;
			break;
		case UNSIGNED + SHORT:
		case UNSIGNED + SHORT + INT:
			ty = ty_ushort;
			break;
		case INT:
		case SIGNED:
		case SIGNED + INT:
			ty = ty_int;
			break;
		case UNSIGNED:
		case UNSIGNED + INT:
			ty = ty_uint;
			break;
		case LONG:
		case LONG + INT:
		case LONG + LONG:
		case LONG + LONG + INT:
		case SIGNED + LONG:
		case SIGNED + LONG + INT:
		case SIGNED + LONG + LONG:
		case SIGNED + LONG + LONG + INT:
			ty = ty_long;
			break;
		case UNSIGNED + LONG:
		case UNSIGNED + LONG + INT:
		case UNSIGNED + LONG + LONG:
		case UNSIGNED + LONG + LONG + INT:
			ty = ty_ulong;
			break;
		case FLOAT: ty = ty_float; break;
		case DOUBLE: ty = ty_double; break;
		case LONG + DOUBLE:
			error_tok(tok, "'long double' is not supported");
		default:
			error_tok(tok, "invalid combination of type specifiers");
		}
		tok = tok->next;
	}
	if (tok == start)
		error_tok(tok, "expected a type");
	*rest = tok;
	return ty;
}

/* 函数参数表 */
static Type *func_params(Token **rest, Token *tok, Type *ty)
{
	if (equal(tok, "void") && equal(tok->next, ")")) {
		*rest = tok->next->next;
		Type *fn = func_type(ty);
		fn->has_params = true;
		return fn;
	}
	Type head = {0};
	Type *cur = &head;
	bool is_variadic = false;
	bool has_params = !equal(tok, ")");
	while (!equal(tok, ")")) {
		if (cur != &head)
			tok = skip(tok, ",");
		if (equal(tok, "...")) {
			is_variadic = true;
			tok = tok->next;
			skip(tok, ")");
			break;
		}
		Type *ty2 = declspec(&tok, tok, NULL);
		ty2 = declarator(&tok, tok, ty2);
		Token *name = ty2->name;
		/* 数组参数退化为指针, 函数参数退化为函数指针 */
		if (ty2->kind == TY_ARRAY) {
			ty2 = pointer_to(ty2->base);
			ty2->name = name;
		} else if (ty2->kind == TY_FUNC) {
			ty2 = pointer_to(ty2);
			ty2->name = name;
		}
		if (ty2->kind == TY_VOID)
			error_tok(tok, "a parameter cannot have type void");
		cur = cur->next = copy_type(ty2);
	}
	ty = func_type(ty);
	ty->params = head.next;
	ty->is_variadic = is_variadic;
	ty->has_params = has_params || is_variadic;
	*rest = tok->next;
	return ty;
}

/* 数组维度: 长度必须是常量表达式 (不支持变长数组) */
static Type *array_dimensions(Token **rest, Token *tok, Type *ty)
{
	while (equal(tok, "static") || equal(tok, "restrict"))
		tok = tok->next;
	if (equal(tok, "]")) {
		ty = type_suffix(rest, tok->next, ty);
		return array_of(ty, -1);
	}
	Token *start = tok;
	Node *expr = conditional(&tok, tok);
	tok = skip(tok, "]");
	ty = type_suffix(rest, tok, ty);
	add_type(expr);
	if (!is_integer(expr->ty))
		error_tok(start, "size of array has non-integer type '%s'", type_name(expr->ty));
	if (!is_const_expr(expr))
		error_tok(start, "variable-length arrays are not supported (array size must be a constant)");
	int64_t len = eval(expr);
	if (len < 0)
		error_tok(start, "size of array is negative");
	if (ty->size < 0)
		error_tok(start, "array has incomplete element type");
	return array_of(ty, (int)len);
}

static Type *type_suffix(Token **rest, Token *tok, Type *ty)
{
	if (equal(tok, "(")) {
		if (ty->kind == TY_ARRAY || ty->kind == TY_FUNC)
			error_tok(tok, "a function cannot return an array or a function");
		return func_params(rest, tok->next, ty);
	}
	if (equal(tok, "["))
		return array_dimensions(rest, tok->next, ty);
	*rest = tok;
	return ty;
}

static Type *pointers(Token **rest, Token *tok, Type *ty)
{
	while (consume(&tok, tok, "*")) {
		ty = pointer_to(ty);
		while (equal(tok, "const") || equal(tok, "volatile") || equal(tok, "restrict") ||
		       equal(tok, "__restrict") || equal(tok, "__restrict__"))
			tok = tok->next;
	}
	*rest = tok;
	return ty;
}

/* declarator = pointers ("(" ident ")" | "(" declarator ")" | ident) type-suffix */
static Type *declarator(Token **rest, Token *tok, Type *ty)
{
	ty = pointers(&tok, tok, ty);
	if (equal(tok, "(") && !is_typename(tok->next) && !equal(tok->next, ")")) {
		/* 例如 int (*fp)(int): 先跳过括号里的部分, 解析完后缀再回头处理括号内 */
		Token *start = tok;
		Type dummy = {0};
		declarator(&tok, start->next, &dummy);
		tok = skip(tok, ")");
		ty = type_suffix(rest, tok, ty);
		return declarator(&tok, start->next, ty);
	}
	Token *name = NULL;
	Token *name_pos = tok;
	if (tok->kind == TK_IDENT) {
		name = tok;
		tok = tok->next;
	}
	ty = type_suffix(&tok, tok, ty);
	*rest = skip_attribute(tok);
	ty->name = name;
	ty->name_pos = name_pos;
	return ty;
}

/* 抽象声明符 (没有名字): 用于类型转换和sizeof */
static Type *abstract_declarator(Token **rest, Token *tok, Type *ty)
{
	ty = pointers(&tok, tok, ty);
	if (equal(tok, "(") && !is_typename(tok->next) && !equal(tok->next, ")")) {
		Token *start = tok;
		Type dummy = {0};
		abstract_declarator(&tok, start->next, &dummy);
		tok = skip(tok, ")");
		ty = type_suffix(rest, tok, ty);
		return abstract_declarator(&tok, start->next, ty);
	}
	return type_suffix(rest, tok, ty);
}

static Type *typename(Token **rest, Token *tok)
{
	Type *ty = declspec(&tok, tok, NULL);
	return abstract_declarator(rest, tok, ty);
}

static bool is_end(Token *tok)
{
	return equal(tok, "}") || (equal(tok, ",") && equal(tok->next, "}"));
}

static bool consume_end(Token **rest, Token *tok)
{
	if (equal(tok, "}")) {
		*rest = tok->next;
		return true;
	}
	if (equal(tok, ",") && equal(tok->next, "}")) {
		*rest = tok->next->next;
		return true;
	}
	return false;
}

/* enum { A, B = 5, C } */
static Type *enum_specifier(Token **rest, Token *tok)
{
	Type *ty = enum_type();
	Token *tag = NULL;
	if (tok->kind == TK_IDENT) {
		tag = tok;
		tok = tok->next;
	}
	if (tag && !equal(tok, "{")) {
		Type *ty2 = find_tag(tag);
		if (!ty2)
			error_tok(tag, "unknown enum type");
		if (ty2->kind != TY_ENUM)
			error_tok(tag, "not an enum tag");
		*rest = tok;
		return ty2;
	}
	tok = skip(tok, "{");
	int i = 0;
	int val = 0;
	while (!consume_end(rest, tok)) {
		if (i++ > 0)
			tok = skip_decl_sep(tok);
		char *name = get_ident(tok);
		tok = tok->next;
		if (equal(tok, "="))
			val = (int)const_expr(&tok, tok->next);
		VarScope *sc = push_scope(name);
		sc->enum_ty = ty;
		sc->enum_val = val++;
	}
	if (tag)
		push_tag_scope(tag, ty);
	return ty;
}

/* 块内的声明: 可以一次声明多个变量, 每个都可以带初始值 */
static Node *declaration(Token **rest, Token *tok, Type *basety, VarAttr *attr)
{
	Node head = {0};
	Node *cur = &head;
	int i = 0;
	while (!equal(tok, ";")) {
		if (i++ > 0)
			tok = skip_decl_sep(tok);
		Type *ty = declarator(&tok, tok, basety);
		if (ty->kind == TY_VOID)
			error_tok(tok, "variable declared void");
		if (!ty->name)
			error_tok(ty->name_pos, "variable name omitted");

		if (attr && attr->is_static) {
			/* 静态局部变量: 实际上是一个名字只在这个块里可见的全局变量 */
			Obj *var = new_anon_gvar(ty);
			push_scope(get_ident(ty->name))->var = var;
			if (equal(tok, "="))
				gvar_initializer(&tok, tok->next, var);
			else
				var->is_tentative = true;
			continue;
		}
		if (attr && attr->is_extern) {
			/* 块内的extern声明: 引用全局对象 */
			Obj *var = new_var(get_ident(ty->name), ty);
			var->label = var->name;
			var->is_definition = false;
			continue;
		}
		if (ty->kind == TY_FUNC) {
			/* 块内的函数声明 */
			Obj *fn = new_var(get_ident(ty->name), ty);
			fn->label = fn->name;
			fn->is_function = true;
			continue;
		}

		Obj *var = new_lvar(get_ident(ty->name), ty);
		if (attr && attr->align)
			var->align = attr->align;
		if (equal(tok, "=")) {
			Node *expr = lvar_initializer(&tok, tok->next, var);
			cur = cur->next = new_unary(ND_EXPR_STMT, expr, tok);
		}
		if (var->ty->size < 0)
			error_tok(ty->name, "variable has incomplete type");
		if (var->ty->kind == TY_VOID)
			error_tok(ty->name, "variable declared void");
	}
	Node *node = new_node(ND_BLOCK, tok);
	node->body = head.next;
	*rest = tok->next;
	return node;
}

/* ---------------- 初始值 ---------------- */

static Token *skip_excess_element(Token *tok)
{
	if (equal(tok, "{")) {
		tok = tok->next;
		while (!consume_end(&tok, tok)) {
			tok = skip_excess_element(tok);
			if (!is_end(tok))
				tok = skip(tok, ",");
		}
		return tok;
	}
	assign(&tok, tok);
	return tok;
}

/* char s[] = "abc" */
static void string_initializer(Token **rest, Token *tok, Initializer *init)
{
	if (init->is_flexible)
		*init = *new_initializer(array_of(init->ty->base, tok->ty->array_len), false);
	int len = init->ty->array_len < tok->ty->array_len ? init->ty->array_len : tok->ty->array_len;
	for (int i = 0; i < len; i++)
		init->children[i]->expr = new_num((unsigned char)tok->str[i], tok);
	*rest = tok->next;
}

/* 数组的指示符 [下标] */
static void array_designator(Token **rest, Token *tok, Type *ty, int *begin, int *end)
{
	*begin = (int)const_expr(&tok, tok->next);
	if (*begin >= ty->array_len && ty->array_len >= 0)
		error_tok(tok, "array designator index exceeds array bounds");
	*end = *begin;
	*rest = skip(tok, "]");
}

static Member *struct_designator(Token **rest, Token *tok, Type *ty)
{
	Token *start = tok;
	tok = skip(tok, ".");
	if (tok->kind != TK_IDENT)
		error_tok(tok, "expected a field designator");
	for (Member *mem = ty->members; mem; mem = mem->next) {
		if (mem->name && mem->name->len == tok->len && sneq(mem->name->loc, tok->loc, tok->len)) {
			*rest = tok->next;
			return mem;
		}
	}
	error_tok(start->next, "struct has no member named '%.*s'", tok->len, tok->loc);
}

static void designation(Token **rest, Token *tok, Initializer *init)
{
	if (equal(tok, "[")) {
		if (init->ty->kind != TY_ARRAY)
			error_tok(tok, "array index in non-array initializer");
		int begin, end;
		array_designator(&tok, tok, init->ty, &begin, &end);
		for (int i = begin; i <= end; i++)
			designation(&tok, tok, init->children[i]);
		*rest = tok;
		return;
	}
	if (equal(tok, ".") && init->ty->kind == TY_STRUCT) {
		Member *mem = struct_designator(&tok, tok, init->ty);
		designation(&tok, tok, init->children[mem->idx]);
		init->expr = NULL;
		*rest = tok;
		return;
	}
	if (equal(tok, ".") && init->ty->kind == TY_UNION) {
		Member *mem = struct_designator(&tok, tok, init->ty);
		init->mem = mem;
		designation(&tok, tok, init->children[mem->idx]);
		*rest = tok;
		return;
	}
	if (equal(tok, "."))
		error_tok(tok, "field name not in record or union initializer");
	if (equal(tok, "="))
		tok = tok->next;
	initializer2(rest, tok, init);
}

/* 不知道长度的数组: 先数一下初始值里有几个元素 */
static int count_array_init_elements(Token *tok, Type *ty)
{
	bool first = true;
	Initializer *dummy = new_initializer(ty->base, true);
	int i = 0, max = 0;
	while (!consume_end(&tok, tok)) {
		if (!first)
			tok = skip(tok, ",");
		first = false;
		if (equal(tok, "[")) {
			i = (int)const_expr(&tok, tok->next);
			if (equal(tok, "..."))
				error_tok(tok, "range designators are not supported");
			tok = skip(tok, "]");
			designation(&tok, tok, dummy);
		} else {
			initializer2(&tok, tok, dummy);
		}
		i++;
		if (i > max)
			max = i;
	}
	return max;
}

static void array_initializer1(Token **rest, Token *tok, Initializer *init)
{
	tok = skip(tok, "{");
	if (init->is_flexible) {
		int len = count_array_init_elements(tok, init->ty);
		*init = *new_initializer(array_of(init->ty->base, len), false);
	}
	bool first = true;
	for (int i = 0; !consume_end(rest, tok); i++) {
		if (!first)
			tok = skip(tok, ",");
		first = false;
		if (equal(tok, "[")) {
			int begin, end;
			array_designator(&tok, tok, init->ty, &begin, &end);
			for (int j = begin; j <= end; j++)
				designation(&tok, tok, init->children[j]);
			i = end;
			continue;
		}
		if (i < init->ty->array_len)
			initializer2(&tok, tok, init->children[i]);
		else
			tok = skip_excess_element(tok);
	}
}

/* 没有大括号的数组初始值 (出现在外层的大括号里) */
static void array_initializer2(Token **rest, Token *tok, Initializer *init, int i)
{
	if (init->is_flexible) {
		int len = count_array_init_elements(tok, init->ty);
		*init = *new_initializer(array_of(init->ty->base, len), false);
	}
	for (; i < init->ty->array_len && !is_end(tok); i++) {
		Token *start = tok;
		if (i > 0)
			tok = skip(tok, ",");
		if (equal(tok, "[") || equal(tok, ".")) {
			*rest = start;
			return;
		}
		initializer2(&tok, tok, init->children[i]);
	}
	*rest = tok;
}

static void struct_initializer1(Token **rest, Token *tok, Initializer *init)
{
	tok = skip(tok, "{");
	Member *mem = init->ty->members;
	bool first = true;
	while (!consume_end(rest, tok)) {
		if (!first)
			tok = skip(tok, ",");
		first = false;
		if (equal(tok, ".")) {
			mem = struct_designator(&tok, tok, init->ty);
			designation(&tok, tok, init->children[mem->idx]);
			mem = mem->next;
			continue;
		}
		if (mem) {
			initializer2(&tok, tok, init->children[mem->idx]);
			mem = mem->next;
		} else {
			tok = skip_excess_element(tok);
		}
	}
}

static void struct_initializer2(Token **rest, Token *tok, Initializer *init, Member *mem)
{
	bool first = true;
	for (; mem && !is_end(tok); mem = mem->next) {
		Token *start = tok;
		if (!first)
			tok = skip(tok, ",");
		first = false;
		if (equal(tok, "[") || equal(tok, ".")) {
			*rest = start;
			return;
		}
		initializer2(&tok, tok, init->children[mem->idx]);
	}
	*rest = tok;
}

static void union_initializer(Token **rest, Token *tok, Initializer *init)
{
	/* 联合只初始化一个成员 (默认第一个) */
	if (equal(tok, "{") && equal(tok->next, ".")) {
		Member *mem = struct_designator(&tok, tok->next, init->ty);
		init->mem = mem;
		designation(&tok, tok, init->children[mem->idx]);
		*rest = skip(tok, "}");
		return;
	}
	init->mem = init->ty->members;
	if (equal(tok, "{")) {
		initializer2(&tok, tok->next, init->children[0]);
		consume(&tok, tok, ",");
		*rest = skip(tok, "}");
	} else {
		initializer2(rest, tok, init->children[0]);
	}
}

static void initializer2(Token **rest, Token *tok, Initializer *init)
{
	if (init->ty->kind == TY_ARRAY && tok->kind == TK_STR) {
		string_initializer(rest, tok, init);
		return;
	}
	if (init->ty->kind == TY_ARRAY) {
		if (equal(tok, "{"))
			array_initializer1(rest, tok, init);
		else
			array_initializer2(rest, tok, init, 0);
		return;
	}
	if (init->ty->kind == TY_STRUCT) {
		if (equal(tok, "{")) {
			struct_initializer1(rest, tok, init);
			return;
		}
		/* 用同类型的结构体表达式初始化: struct S b = a; */
		Node *expr = assign(rest, tok);
		add_type(expr);
		if (expr->ty->kind == TY_STRUCT) {
			init->expr = expr;
			return;
		}
		struct_initializer2(rest, tok, init, init->ty->members);
		return;
	}
	if (init->ty->kind == TY_UNION) {
		union_initializer(rest, tok, init);
		return;
	}
	if (equal(tok, "{")) {
		/* 标量也可以用大括号: int x = {3}; */
		initializer2(&tok, tok->next, init);
		while (!consume_end(rest, tok))   /* 多余的值 (GCC只给出警告): 跳过 */
			tok = skip_excess_element(skip(tok, ","));
		return;
	}
	init->expr = assign(rest, tok);
}

static Type *copy_struct_type(Type *ty)
{
	ty = copy_type(ty);
	Member head = {0};
	Member *cur = &head;
	for (Member *mem = ty->members; mem; mem = mem->next) {
		Member *m = xalloc(sizeof(Member));
		*m = *mem;
		cur = cur->next = m;
	}
	ty->members = head.next;
	return ty;
}

static Initializer *initializer(Token **rest, Token *tok, Type *ty, Type **new_ty)
{
	Initializer *init = new_initializer(ty, true);
	initializer2(rest, tok, init);
	if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && ty->is_flexible) {
		ty = copy_struct_type(ty);
		Member *mem = ty->members;
		while (mem->next)
			mem = mem->next;
		mem->ty = init->children[mem->idx]->ty;
		ty->size += mem->ty->size;
		*new_ty = ty;
		return init;
	}
	*new_ty = init->ty;
	return init;
}

static Node *init_desg_expr(InitDesg *desg, Token *tok)
{
	if (desg->var)
		return new_var_node(desg->var, tok);
	if (desg->member) {
		Node *node = new_unary(ND_MEMBER, init_desg_expr(desg->next, tok), tok);
		node->member = desg->member;
		return node;
	}
	Node *lhs = init_desg_expr(desg->next, tok);
	Node *rhs = new_num(desg->idx, tok);
	return new_unary(ND_DEREF, new_add(lhs, rhs, tok), tok);
}

/* 把初始值树展开成一串赋值表达式 */
static Node *create_lvar_init(Initializer *init, Type *ty, InitDesg *desg, Token *tok)
{
	if (ty->kind == TY_ARRAY) {
		Node *node = new_node(ND_NULL_EXPR, tok);
		for (int i = 0; i < ty->array_len; i++) {
			InitDesg desg2 = {desg, i};
			Node *rhs = create_lvar_init(init->children[i], ty->base, &desg2, tok);
			node = new_binary(ND_COMMA, node, rhs, tok);
		}
		return node;
	}
	if (ty->kind == TY_STRUCT && !init->expr) {
		Node *node = new_node(ND_NULL_EXPR, tok);
		for (Member *mem = ty->members; mem; mem = mem->next) {
			InitDesg desg2 = {desg, 0, mem};
			Node *rhs = create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
			node = new_binary(ND_COMMA, node, rhs, tok);
		}
		return node;
	}
	if (ty->kind == TY_UNION) {
		Member *mem = init->mem ? init->mem : ty->members;
		InitDesg desg2 = {desg, 0, mem};
		return create_lvar_init(init->children[mem->idx], mem->ty, &desg2, tok);
	}
	if (!init->expr)
		return new_node(ND_NULL_EXPR, tok);
	Node *lhs = init_desg_expr(desg, tok);
	return new_binary(ND_ASSIGN, lhs, init->expr, tok);
}

/*
	局部变量的初始化: 先把整个变量清零, 再逐个赋值给出的元素
	(C规定没有给出初始值的元素为0)
*/
static Node *lvar_initializer(Token **rest, Token *tok, Obj *var)
{
	Initializer *init = initializer(rest, tok, var->ty, &var->ty);
	InitDesg desg = {NULL, 0, NULL, var};
	Node *lhs = new_node(ND_MEMZERO, tok);
	lhs->var = var;
	Node *rhs = create_lvar_init(init, var->ty, &desg, tok);
	return new_binary(ND_COMMA, lhs, rhs, tok);
}

static void write_buf(char *buf, uint64_t val, int sz)
{
	for (int i = 0; i < sz; i++)
		buf[i] = (char)(val >> (8 * i));
}

/* 全局变量的初始值: 在编译时算出每个字节; 地址常量记成重定位, 汇编时填入 */
static Relocation *write_gvar_data(Relocation *cur, Initializer *init, Type *ty, char *buf, int offset)
{
	if (ty->kind == TY_ARRAY) {
		int sz = ty->base->size;
		for (int i = 0; i < ty->array_len; i++)
			cur = write_gvar_data(cur, init->children[i], ty->base, buf, offset + sz * i);
		return cur;
	}
	if (ty->kind == TY_STRUCT) {
		for (Member *mem = ty->members; mem; mem = mem->next)
			cur = write_gvar_data(cur, init->children[mem->idx], mem->ty, buf, offset + mem->offset);
		return cur;
	}
	if (ty->kind == TY_UNION) {
		Member *mem = init->mem ? init->mem : ty->members;
		if (!mem)
			return cur;
		return write_gvar_data(cur, init->children[mem->idx], mem->ty, buf, offset);
	}
	if (!init->expr)
		return cur;
	char **label = NULL;
	add_type(init->expr);
	if (!is_const_expr(init->expr) && init->expr->kind != ND_ADDR && init->expr->kind != ND_VAR &&
	    init->expr->kind != ND_CAST && init->expr->kind != ND_ADD && init->expr->kind != ND_SUB)
		error_tok(init->expr->tok, "initializer element is not a compile-time constant");
	/* 转换成变量的类型: 例如 int n = 2.5; double d = 1; _Bool b = 3; */
	Node *conv = new_cast(init->expr, ty);
	if (is_flonum(ty)) {
		union { double d; uint64_t b; } u64 = {.d = eval_double(conv)};
		union { float f; uint32_t b; } u32 = {.f = (float)u64.d};
		write_buf(buf + offset, ty->kind == TY_FLOAT ? u32.b : u64.b, ty->size);
		return cur;
	}
	uint64_t val = (uint64_t)eval2(conv, &label);
	if (!label) {
		write_buf(buf + offset, val, ty->size);
		return cur;
	}
	if (ty->size != 8)
		error_tok(init->expr->tok, "an address can only initialize an 8-byte object");
	Relocation *rel = xalloc(sizeof(Relocation));
	rel->offset = offset;
	rel->label = *label;
	rel->addend = (long)val;
	cur->next = rel;
	return cur->next;
}

static void gvar_initializer(Token **rest, Token *tok, Obj *var)
{
	Initializer *init = initializer(rest, tok, var->ty, &var->ty);
	Relocation head = {0};
	char *buf = xalloc(var->ty->size > 0 ? var->ty->size : 1);
	write_gvar_data(&head, init, var->ty, buf, 0);
	var->init_data = buf;
	var->rel = head.next;
}

/* ---------------- 语句 ---------------- */

static bool is_typename(Token *tok)
{
	static HashMap map;
	if (map.capacity == 0) {
		static const char *kw[] = {
			"void", "_Bool", "char", "short", "int", "long", "struct", "union", "typedef", "enum",
			"static", "extern", "_Alignas", "signed", "unsigned", "const", "volatile", "auto",
			"register", "restrict", "__restrict", "__restrict__", "_Noreturn", "inline", "__inline",
			"__inline__", "__attribute__", "float", "double", "_Complex",
		};
		for (int i = 0; i < (int)(sizeof(kw) / sizeof(*kw)); i++)
			hashmap_put(&map, kw[i], (void *)1);
	}
	return hashmap_get2(&map, tok->loc, tok->len) || find_typedef(tok);
}

/* _Static_assert(常量表达式, "消息"); */
static Token *static_assert_decl(Token *tok)
{
	Token *start = tok;
	tok = skip(tok->next, "(");
	int64_t v = const_expr(&tok, tok);
	char *msg = NULL;
	if (consume(&tok, tok, ",")) {
		if (tok->kind != TK_STR)
			error_tok(tok, "expected a string literal");
		msg = tok->str;
		tok = tok->next;
	}
	tok = skip(tok, ")");
	if (!v)
		error_tok(start, "static assertion failed%s%s", msg ? ": " : "", msg ? msg : "");
	return skip(tok, ";");
}

static Node *stmt(Token **rest, Token *tok)
{
	if (equal(tok, "return")) {
		Node *node = new_node(ND_RETURN, tok);
		if (consume(rest, tok->next, ";")) {
			if (current_fn->ty->return_ty->kind != TY_VOID)
				warn_tok(tok, "'return' with no value in a function returning non-void");
			return node;
		}
		Node *exp = expr(&tok, tok->next);
		*rest = skip(tok, ";");
		add_type(exp);
		Type *ty = current_fn->ty->return_ty;
		if (ty->kind == TY_VOID) {
			if (exp->ty->kind != TY_VOID)
				error_tok(exp->tok, "'return' with a value in a function returning void");
			node->lhs = exp;
		} else {
			node->lhs = new_cast(exp, ty);
		}
		return node;
	}
	if (equal(tok, "if")) {
		Node *node = new_node(ND_IF, tok);
		tok = skip(tok->next, "(");
		node->cond = expr(&tok, tok);
		tok = skip(tok, ")");
		node->then = stmt(&tok, tok);
		if (equal(tok, "else"))
			node->els = stmt(&tok, tok->next);
		*rest = tok;
		return node;
	}
	if (equal(tok, "switch")) {
		Node *node = new_node(ND_SWITCH, tok);
		tok = skip(tok->next, "(");
		node->cond = expr(&tok, tok);
		add_type(node->cond);
		if (!is_integer(node->cond->ty))
			error_tok(node->cond->tok, "switch quantity is not an integer");
		tok = skip(tok, ")");
		Node *sw = current_switch;
		current_switch = node;
		char *brk = brk_label;
		brk_label = node->brk_label = new_unique_name();
		node->then = stmt(rest, tok);
		current_switch = sw;
		brk_label = brk;
		return node;
	}
	if (equal(tok, "case")) {
		if (!current_switch)
			error_tok(tok, "'case' label not within a switch statement");
		Node *node = new_node(ND_CASE, tok);
		int64_t begin = const_expr(&tok, tok->next);
		int64_t end = begin;
		if (equal(tok, "...")) {
			end = const_expr(&tok, tok->next);
			if (end < begin)
				error_tok(tok, "empty case range specified");
		}
		tok = skip(tok, ":");
		node->label = new_unique_name();
		node->lhs = stmt(rest, tok);
		node->begin = begin;
		node->end = end;
		node->case_next = current_switch->case_next;
		current_switch->case_next = node;
		return node;
	}
	if (equal(tok, "default")) {
		if (!current_switch)
			error_tok(tok, "'default' label not within a switch statement");
		if (current_switch->default_case)
			error_tok(tok, "multiple default labels in one switch");
		Node *node = new_node(ND_CASE, tok);
		tok = skip(tok->next, ":");
		node->label = new_unique_name();
		node->lhs = stmt(rest, tok);
		current_switch->default_case = node;
		return node;
	}
	if (equal(tok, "for")) {
		Node *node = new_node(ND_FOR, tok);
		tok = skip(tok->next, "(");
		enter_scope();
		char *brk = brk_label;
		char *cont = cont_label;
		brk_label = node->brk_label = new_unique_name();
		cont_label = node->cont_label = new_unique_name();
		if (is_typename(tok)) {
			Type *basety = declspec(&tok, tok, NULL);
			node->init = declaration(&tok, tok, basety, NULL);
		} else {
			node->init = expr_stmt(&tok, tok);
		}
		if (!equal(tok, ";"))
			node->cond = expr(&tok, tok);
		tok = skip(tok, ";");
		if (!equal(tok, ")"))
			node->inc = expr(&tok, tok);
		tok = skip(tok, ")");
		node->then = stmt(rest, tok);
		leave_scope();
		brk_label = brk;
		cont_label = cont;
		return node;
	}
	if (equal(tok, "while")) {
		Node *node = new_node(ND_FOR, tok);
		tok = skip(tok->next, "(");
		node->cond = expr(&tok, tok);
		tok = skip(tok, ")");
		char *brk = brk_label;
		char *cont = cont_label;
		brk_label = node->brk_label = new_unique_name();
		cont_label = node->cont_label = new_unique_name();
		node->then = stmt(rest, tok);
		brk_label = brk;
		cont_label = cont;
		return node;
	}
	if (equal(tok, "do")) {
		Node *node = new_node(ND_DO, tok);
		char *brk = brk_label;
		char *cont = cont_label;
		brk_label = node->brk_label = new_unique_name();
		cont_label = node->cont_label = new_unique_name();
		node->then = stmt(&tok, tok->next);
		brk_label = brk;
		cont_label = cont;
		tok = skip(tok, "while");
		tok = skip(tok, "(");
		node->cond = expr(&tok, tok);
		tok = skip(tok, ")");
		*rest = skip(tok, ";");
		return node;
	}
	if (equal(tok, "goto")) {
		Node *node = new_node(ND_GOTO, tok);
		node->label = get_ident(tok->next);
		node->goto_next = gotos;
		gotos = node;
		*rest = skip(tok->next->next, ";");
		return node;
	}
	if (equal(tok, "break")) {
		if (!brk_label)
			error_tok(tok, "break statement not within loop or switch");
		Node *node = new_node(ND_GOTO, tok);
		node->unique_label = brk_label;
		*rest = skip(tok->next, ";");
		return node;
	}
	if (equal(tok, "continue")) {
		if (!cont_label)
			error_tok(tok, "continue statement not within a loop");
		Node *node = new_node(ND_GOTO, tok);
		node->unique_label = cont_label;
		*rest = skip(tok->next, ";");
		return node;
	}
	if (tok->kind == TK_IDENT && equal(tok->next, ":")) {
		Node *node = new_node(ND_LABEL, tok);
		node->label = xstrndup(tok->loc, tok->len);
		node->unique_label = new_unique_name();
		node->lhs = stmt(rest, tok->next->next);
		node->goto_next = labels;
		labels = node;
		return node;
	}
	if (equal(tok, "{"))
		return compound_stmt(rest, tok->next);
	return expr_stmt(rest, tok);
}

static Node *compound_stmt(Token **rest, Token *tok)
{
	Node *node = new_node(ND_BLOCK, tok);
	Node head = {0};
	Node *cur = &head;
	enter_scope();
	while (!equal(tok, "}")) {
		if (tok->kind == TK_EOF)
			error_tok(tok, "expected '}' at end of input");
		if (equal(tok, "_Static_assert")) {
			tok = static_assert_decl(tok);
			continue;
		}
		if (is_typename(tok) && !equal(tok->next, ":")) {
			VarAttr attr = {0};
			Type *basety = declspec(&tok, tok, &attr);
			if (attr.is_typedef) {
				tok = parse_typedef(tok, basety);
				continue;
			}
			if (is_function(tok) && !attr.is_extern && !attr.is_static) {
				/* 块内的函数原型 */
				Type *ty = declarator(&tok, tok, basety);
				Obj *fn = new_var(get_ident(ty->name), ty);
				fn->label = fn->name;
				fn->is_function = true;
				tok = skip(tok, ";");
				continue;
			}
			cur = cur->next = declaration(&tok, tok, basety, &attr);
		} else {
			cur = cur->next = stmt(&tok, tok);
		}
		add_type(cur);
	}
	leave_scope();
	node->body = head.next;
	*rest = tok->next;
	return node;
}

static Node *expr_stmt(Token **rest, Token *tok)
{
	if (equal(tok, ";")) {
		*rest = tok->next;
		return new_node(ND_BLOCK, tok);
	}
	Node *node = new_node(ND_EXPR_STMT, tok);
	node->lhs = expr(&tok, tok);
	*rest = skip(tok, ";");
	return node;
}

/* ---------------- 表达式 ---------------- */

static Node *expr(Token **rest, Token *tok)
{
	Node *node = assign(&tok, tok);
	if (equal(tok, ","))
		return new_binary(ND_COMMA, node, expr(rest, tok->next), tok);
	*rest = tok;
	return node;
}

/* 常量求值 (数组长度、case、枚举值、全局变量初始值) */
static int64_t eval(Node *node)
{
	return eval2(node, NULL);
}

/* 作为条件时的真假 */
bool eval_truth(Node *node)
{
	add_type(node);
	return is_flonum(node->ty) ? eval_double(node) != 0 : eval(node) != 0;
}

/*
	浮点常量求值。float运算先用double算再舍入成float, 结果与直接用float算相同
	(double的有效位比float的两倍还多2位)。NaN统一成RISC-V硬件产生的那一种, 这样在宿主机和Astra上结果相同
*/
static double eval_double(Node *node)
{
	union { uint64_t b; double d; } v = {0};
	add_type(node);
	if (is_integer(node->ty)) {
		int64_t n = eval(node);
		return node->ty->is_unsigned ? (double)(uint64_t)n : (double)n;
	}
	switch (node->kind) {
	case ND_NUM: return node->fval;
	case ND_NEG: return -eval_double(node->lhs);
	case ND_COMMA: return eval_double(node->rhs);
	case ND_COND: return eval_double(eval_truth(node->cond) ? node->then : node->els);
	case ND_ADD: v.d = eval_double(node->lhs) + eval_double(node->rhs); break;
	case ND_SUB: v.d = eval_double(node->lhs) - eval_double(node->rhs); break;
	case ND_MUL: v.d = eval_double(node->lhs) * eval_double(node->rhs); break;
	case ND_DIV: v.d = eval_double(node->lhs) / eval_double(node->rhs); break;
	case ND_CAST: v.d = eval_double(node->lhs); break;
	default: error_tok(node->tok, "not a compile-time constant");
	}
	if (v.d != v.d) {
		if (node->kind != ND_CAST)
			v.b = (uint64_t)0x7ff8 << 48;
		return v.d;
	}
	if (node->ty->kind != TY_FLOAT)
		return v.d;
	if (node->kind != ND_CAST || !is_integer(node->lhs->ty))
		return (float)v.d;
	/* 64位整数转成float不能经过double (会舍入两次) */
	int64_t n = eval(node->lhs);
	return node->lhs->ty->is_unsigned ? (float)(uint64_t)n : (float)n;
}

/* 浮点数转换成整数: 去掉小数部分; 超出范围时与RISC-V的指令一样取最接近的值 (C没有规定) */
static int64_t double_to_int(double d, Type *ty)
{
	double two63 = 9223372036854775808.0;
	if (ty->is_unsigned && ty->size == 8) {
		if (d != d || d >= 2 * two63)
			return -1;
		return d <= 0 ? 0 : d >= two63 ? (int64_t)((uint64_t)(int64_t)(d - two63) | (uint64_t)1 << 63) : (int64_t)d;
	}
	double hi = ty->size == 8 ? two63 : ty->is_unsigned ? 4294967296.0 : 2147483648.0;
	double lo = ty->is_unsigned ? 0 : -hi;
	if (d != d || d >= hi)
		return ty->size == 8 ? (int64_t)(((uint64_t)1 << 63) - 1) : (int64_t)hi - 1;
	return d <= lo ? (int64_t)lo : (int64_t)d;
}

/*
	label非NULL时允许结果是"某个全局对象的地址 + 常量":
	*label被设成那个对象的标签, 返回值是偏移
*/
static int64_t eval2(Node *node, char ***label)
{
	add_type(node);
	switch (node->kind) {
	case ND_ADD:
		return eval2(node->lhs, label) + eval(node->rhs);
	case ND_SUB:
		/* 同一个对象内两个地址之差 (&a[5] - &a[0]) 是常量 */
		if (node->rhs->ty->base) {
			char **l1 = NULL, **l2 = NULL;
			int64_t a = eval2(node->lhs, &l1);
			int64_t b = eval2(node->rhs, &l2);
			if (!l1 || !l2 || !seq(*l1, *l2))
				error_tok(node->tok, "not a compile-time constant");
			return a - b;
		}
		return eval2(node->lhs, label) - eval(node->rhs);
	case ND_MUL:
		return eval(node->lhs) * eval(node->rhs);
	case ND_DIV: {
		int64_t r = eval(node->rhs);
		if (r == 0)
			error_tok(node->tok, "division by zero in constant expression");
		if (node->ty->is_unsigned)
			return (int64_t)((uint64_t)eval(node->lhs) / (uint64_t)r);
		return eval(node->lhs) / r;
	}
	case ND_NEG:
		return -eval(node->lhs);
	case ND_MOD: {
		int64_t r = eval(node->rhs);
		if (r == 0)
			error_tok(node->tok, "division by zero in constant expression");
		if (node->ty->is_unsigned)
			return (int64_t)((uint64_t)eval(node->lhs) % (uint64_t)r);
		return eval(node->lhs) % r;
	}
	case ND_BITAND:
		return eval(node->lhs) & eval(node->rhs);
	case ND_BITOR:
		return eval(node->lhs) | eval(node->rhs);
	case ND_BITXOR:
		return eval(node->lhs) ^ eval(node->rhs);
	case ND_SHL:
		return (int64_t)((uint64_t)eval(node->lhs) << (eval(node->rhs) & 63));
	case ND_SHR:
		if (node->ty->is_unsigned && node->ty->size == 8)
			return (int64_t)((uint64_t)eval(node->lhs) >> (eval(node->rhs) & 63));
		if (node->ty->is_unsigned)
			return (int64_t)((uint32_t)eval(node->lhs) >> (eval(node->rhs) & 31));
		return eval(node->lhs) >> (eval(node->rhs) & 63);
	case ND_EQ:
		if (is_flonum(node->lhs->ty))
			return eval_double(node->lhs) == eval_double(node->rhs);
		return eval(node->lhs) == eval(node->rhs);
	case ND_NE:
		if (is_flonum(node->lhs->ty))
			return eval_double(node->lhs) != eval_double(node->rhs);
		return eval(node->lhs) != eval(node->rhs);
	case ND_LT:
		if (is_flonum(node->lhs->ty))
			return eval_double(node->lhs) < eval_double(node->rhs);
		if (node->lhs->ty->is_unsigned)
			return (uint64_t)eval(node->lhs) < (uint64_t)eval(node->rhs);
		return eval(node->lhs) < eval(node->rhs);
	case ND_LE:
		if (is_flonum(node->lhs->ty))
			return eval_double(node->lhs) <= eval_double(node->rhs);
		if (node->lhs->ty->is_unsigned)
			return (uint64_t)eval(node->lhs) <= (uint64_t)eval(node->rhs);
		return eval(node->lhs) <= eval(node->rhs);
	case ND_COND:
		return eval_truth(node->cond) ? eval2(node->then, label) : eval2(node->els, label);
	case ND_COMMA:
		return eval2(node->rhs, label);
	case ND_NOT:
		return !eval_truth(node->lhs);
	case ND_BITNOT:
		return ~eval(node->lhs);
	case ND_LOGAND:
		return eval_truth(node->lhs) && eval_truth(node->rhs);
	case ND_LOGOR:
		return eval_truth(node->lhs) || eval_truth(node->rhs);
	case ND_CAST: {
		if (is_flonum(node->lhs->ty) && node->ty->kind == TY_BOOL)
			return eval_truth(node->lhs);
		int64_t val = is_flonum(node->lhs->ty) ? double_to_int(eval_double(node->lhs), node->ty) : eval2(node->lhs, label);
		if (is_integer(node->ty)) {
			switch (node->ty->size) {
			case 1:
				if (node->ty->kind == TY_BOOL)
					return val != 0;
				return node->ty->is_unsigned ? (uint8_t)val : (int8_t)val;
			case 2: return node->ty->is_unsigned ? (uint16_t)val : (int16_t)val;
			case 4: return node->ty->is_unsigned ? (uint32_t)val : (int32_t)val;
			}
		}
		return val;
	}
	case ND_ADDR:
		return eval_rval(node->lhs, label);
	case ND_MEMBER:
		if (!label)
			error_tok(node->tok, "not a compile-time constant");
		if (node->ty->kind != TY_ARRAY)
			error_tok(node->tok, "invalid initializer");
		return eval_rval(node->lhs, label) + node->member->offset;
	case ND_VAR:
		if (!label)
			error_tok(node->tok, "not a compile-time constant");
		if (node->var->ty->kind != TY_ARRAY && node->var->ty->kind != TY_FUNC)
			error_tok(node->tok, "initializer element is not a compile-time constant");
		*label = &node->var->label;
		return 0;
	case ND_NUM:
		return node->val;
	default:
		break;
	}
	error_tok(node->tok, "not a compile-time constant");
}

static int64_t eval_rval(Node *node, char ***label)
{
	switch (node->kind) {
	case ND_VAR:
		if (node->var->is_local)
			error_tok(node->tok, "not a compile-time constant (address of a local variable)");
		*label = &node->var->label;
		return 0;
	case ND_DEREF:
		return eval2(node->lhs, label);
	case ND_MEMBER:
		return eval_rval(node->lhs, label) + node->member->offset;
	default:
		break;
	}
	error_tok(node->tok, "invalid initializer");
}

bool is_const_expr(Node *node)
{
	add_type(node);
	switch (node->kind) {
	case ND_ADD:
	case ND_SUB:
	case ND_MUL:
	case ND_DIV:
	case ND_BITAND:
	case ND_BITOR:
	case ND_BITXOR:
	case ND_SHL:
	case ND_SHR:
	case ND_EQ:
	case ND_NE:
	case ND_LT:
	case ND_LE:
	case ND_LOGAND:
	case ND_LOGOR:
	case ND_MOD:
		return is_const_expr(node->lhs) && is_const_expr(node->rhs);
	case ND_COND:
		if (!is_const_expr(node->cond))
			return false;
		return is_const_expr(eval_truth(node->cond) ? node->then : node->els);
	case ND_COMMA:
		return is_const_expr(node->rhs);
	case ND_NEG:
	case ND_NOT:
	case ND_BITNOT:
	case ND_CAST:
		return is_const_expr(node->lhs);
	case ND_NUM:
		return true;
	default:
		return false;
	}
}

int64_t const_expr(Token **rest, Token *tok)
{
	Node *node = conditional(rest, tok);
	add_type(node);
	if (!is_const_expr(node))
		error_tok(tok, "expression is not a compile-time constant");
	if (!is_integer(node->ty) && node->ty->kind != TY_PTR)
		error_tok(tok, "expression is not an integer constant");
	return eval(node);
}

/*
	复合赋值 A op= B 改写成
	  tmp = &A, *tmp = *tmp op B
	这样A只求值一次 (A可能有副作用, 例如 a[i++] += 1)
*/
static Node *to_assign(Node *binary)
{
	add_type(binary->lhs);
	add_type(binary->rhs);
	Token *tok = binary->tok;
	Obj *var = new_lvar("", pointer_to(binary->lhs->ty));
	Node *expr1 = new_binary(ND_ASSIGN, new_var_node(var, tok), new_unary(ND_ADDR, binary->lhs, tok), tok);
	Node *expr2 = new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(var, tok), tok),
				 new_binary(binary->kind, new_unary(ND_DEREF, new_var_node(var, tok), tok), binary->rhs, tok),
				 tok);
	return new_binary(ND_COMMA, expr1, expr2, tok);
}

static void check_lvalue(Node *node, Token *tok)
{
	add_type(node);
	switch (node->kind) {
	case ND_VAR:
	case ND_DEREF:
	case ND_MEMBER:
		if (node->kind == ND_VAR && node->var->ty->kind == TY_FUNC)
			break;
		return;
	default:
		break;
	}
	error_tok(tok, "lvalue required as left operand of assignment");
}

static Node *assign(Token **rest, Token *tok)
{
	Node *node = conditional(&tok, tok);
	static const struct { const char *op; NodeKind kind; } ops[] = {
		{"+=", ND_ADD}, {"-=", ND_SUB}, {"*=", ND_MUL}, {"/=", ND_DIV}, {"%=", ND_MOD},
		{"&=", ND_BITAND}, {"|=", ND_BITOR}, {"^=", ND_BITXOR}, {"<<=", ND_SHL}, {">>=", ND_SHR},
	};
	if (equal(tok, "=")) {
		check_lvalue(node, tok);
		return new_binary(ND_ASSIGN, node, assign(rest, tok->next), tok);
	}
	for (int i = 0; i < (int)(sizeof(ops) / sizeof(*ops)); i++) {
		if (equal(tok, ops[i].op)) {
			check_lvalue(node, tok);
			Node *rhs = assign(rest, tok->next);
			if (ops[i].kind == ND_ADD)
				return to_assign(new_add(node, rhs, tok));
			if (ops[i].kind == ND_SUB)
				return to_assign(new_sub(node, rhs, tok));
			return to_assign(new_binary(ops[i].kind, node, rhs, tok));
		}
	}
	*rest = tok;
	return node;
}

static Node *conditional(Token **rest, Token *tok)
{
	Node *cond = logor(&tok, tok);
	if (!equal(tok, "?")) {
		*rest = tok;
		return cond;
	}
	Node *node = new_node(ND_COND, tok);
	node->cond = cond;
	node->then = expr(&tok, tok->next);
	tok = skip(tok, ":");
	node->els = conditional(rest, tok);
	return node;
}

static Node *logor(Token **rest, Token *tok)
{
	Node *node = logand(&tok, tok);
	while (equal(tok, "||")) {
		Token *start = tok;
		node = new_binary(ND_LOGOR, node, logand(&tok, tok->next), start);
	}
	*rest = tok;
	return node;
}

static Node *logand(Token **rest, Token *tok)
{
	Node *node = bitor(&tok, tok);
	while (equal(tok, "&&")) {
		Token *start = tok;
		node = new_binary(ND_LOGAND, node, bitor(&tok, tok->next), start);
	}
	*rest = tok;
	return node;
}

static Node *bitor(Token **rest, Token *tok)
{
	Node *node = bitxor(&tok, tok);
	while (equal(tok, "|")) {
		Token *start = tok;
		node = new_binary(ND_BITOR, node, bitxor(&tok, tok->next), start);
	}
	*rest = tok;
	return node;
}

static Node *bitxor(Token **rest, Token *tok)
{
	Node *node = bitand(&tok, tok);
	while (equal(tok, "^")) {
		Token *start = tok;
		node = new_binary(ND_BITXOR, node, bitand(&tok, tok->next), start);
	}
	*rest = tok;
	return node;
}

static Node *bitand(Token **rest, Token *tok)
{
	Node *node = equality(&tok, tok);
	while (equal(tok, "&")) {
		Token *start = tok;
		node = new_binary(ND_BITAND, node, equality(&tok, tok->next), start);
	}
	*rest = tok;
	return node;
}

static Node *equality(Token **rest, Token *tok)
{
	Node *node = relational(&tok, tok);
	for (;;) {
		Token *start = tok;
		if (equal(tok, "==")) {
			node = new_binary(ND_EQ, node, relational(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, "!=")) {
			node = new_binary(ND_NE, node, relational(&tok, tok->next), start);
			continue;
		}
		*rest = tok;
		return node;
	}
}

static Node *relational(Token **rest, Token *tok)
{
	Node *node = shift(&tok, tok);
	for (;;) {
		Token *start = tok;
		if (equal(tok, "<")) {
			node = new_binary(ND_LT, node, shift(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, "<=")) {
			node = new_binary(ND_LE, node, shift(&tok, tok->next), start);
			continue;
		}
		/* a > b 改写成 b < a */
		if (equal(tok, ">")) {
			node = new_binary(ND_LT, shift(&tok, tok->next), node, start);
			continue;
		}
		if (equal(tok, ">=")) {
			node = new_binary(ND_LE, shift(&tok, tok->next), node, start);
			continue;
		}
		*rest = tok;
		return node;
	}
}

static Node *shift(Token **rest, Token *tok)
{
	Node *node = add(&tok, tok);
	for (;;) {
		Token *start = tok;
		if (equal(tok, "<<")) {
			node = new_binary(ND_SHL, node, add(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, ">>")) {
			node = new_binary(ND_SHR, node, add(&tok, tok->next), start);
			continue;
		}
		*rest = tok;
		return node;
	}
}

/*
	加法: 指针 + 整数 时整数要乘以元素大小 (p + 1 指向下一个元素)
*/
static Node *new_add(Node *lhs, Node *rhs, Token *tok)
{
	add_type(lhs);
	add_type(rhs);
	if (is_numeric(lhs->ty) && is_numeric(rhs->ty))
		return new_binary(ND_ADD, lhs, rhs, tok);
	if (lhs->ty->base && rhs->ty->base)
		error_tok(tok, "invalid operands to binary + (two pointers)");
	/* 整数 + 指针 -> 指针 + 整数 */
	if (!lhs->ty->base && rhs->ty->base) {
		Node *tmp = lhs;
		lhs = rhs;
		rhs = tmp;
	}
	if (!lhs->ty->base || !is_integer(rhs->ty))
		error_tok(tok, "invalid operands to binary +");
	if (lhs->ty->base->kind == TY_VOID)
		error_tok(tok, "arithmetic on a pointer to void");
	rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_long(lhs->ty->base->size, tok), tok);
	return new_binary(ND_ADD, lhs, rhs, tok);
}

static Node *new_sub(Node *lhs, Node *rhs, Token *tok)
{
	add_type(lhs);
	add_type(rhs);
	if (is_numeric(lhs->ty) && is_numeric(rhs->ty))
		return new_binary(ND_SUB, lhs, rhs, tok);
	/* 指针 - 整数 */
	if (lhs->ty->base && is_integer(rhs->ty)) {
		if (lhs->ty->base->kind == TY_VOID)
			error_tok(tok, "arithmetic on a pointer to void");
		rhs = new_binary(ND_MUL, new_cast(rhs, ty_long), new_long(lhs->ty->base->size, tok), tok);
		add_type(rhs);
		Node *node = new_binary(ND_SUB, lhs, rhs, tok);
		node->ty = lhs->ty;
		return node;
	}
	/* 指针 - 指针: 相差的元素个数 */
	if (lhs->ty->base && rhs->ty->base) {
		Node *node = new_binary(ND_SUB, lhs, rhs, tok);
		node->ty = ty_long;
		int sz = lhs->ty->base->size;
		if (sz <= 0)
			sz = 1;
		return new_binary(ND_DIV, node, new_num(sz, tok), tok);
	}
	error_tok(tok, "invalid operands to binary -");
}

static Node *add(Token **rest, Token *tok)
{
	Node *node = mul(&tok, tok);
	for (;;) {
		Token *start = tok;
		if (equal(tok, "+")) {
			node = new_add(node, mul(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, "-")) {
			node = new_sub(node, mul(&tok, tok->next), start);
			continue;
		}
		*rest = tok;
		return node;
	}
}

static Node *mul(Token **rest, Token *tok)
{
	Node *node = cast(&tok, tok);
	for (;;) {
		Token *start = tok;
		if (equal(tok, "*")) {
			node = new_binary(ND_MUL, node, cast(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, "/")) {
			node = new_binary(ND_DIV, node, cast(&tok, tok->next), start);
			continue;
		}
		if (equal(tok, "%")) {
			node = new_binary(ND_MOD, node, cast(&tok, tok->next), start);
			continue;
		}
		*rest = tok;
		return node;
	}
}

static Node *cast(Token **rest, Token *tok)
{
	if (equal(tok, "(") && is_typename(tok->next)) {
		Token *start = tok;
		Type *ty = typename(&tok, tok->next);
		tok = skip(tok, ")");
		if (equal(tok, "{"))
			return unary(rest, start);   /* 复合字面量 (type){...}, 由postfix处理 */
		Node *node = new_cast(cast(rest, tok), ty);
		node->tok = start;
		if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION))
			error_tok(start, "cannot cast to a struct or union type");
		return node;
	}
	return unary(rest, tok);
}

/* ++i 改写成 i += 1, --i 改写成 i -= 1 */
static Node *new_inc_dec(Node *node, Token *tok, int addend)
{
	add_type(node);
	if (is_flonum(node->ty)) {
		/* 浮点数加1再减1不一定是原来的值, 要先把旧值存下来: (p = &i, old = *p, *p = old + 1, old) */
		Obj *p = new_lvar("", pointer_to(node->ty)), *old = new_lvar("", node->ty);
		Node *save_p = new_binary(ND_ASSIGN, new_var_node(p, tok), new_unary(ND_ADDR, node, tok), tok);
		Node *save = new_binary(ND_ASSIGN, new_var_node(old, tok), new_unary(ND_DEREF, new_var_node(p, tok), tok), tok);
		Node *update = new_binary(ND_ASSIGN, new_unary(ND_DEREF, new_var_node(p, tok), tok),
					  new_add(new_var_node(old, tok), new_num(addend, tok), tok), tok);
		return new_binary(ND_COMMA, save_p, new_binary(ND_COMMA, save,
			new_binary(ND_COMMA, update, new_var_node(old, tok), tok), tok), tok);
	}
	return new_cast(new_add(to_assign(new_add(node, new_num(addend, tok), tok)), new_num(-addend, tok), tok), node->ty);
}

static Node *unary(Token **rest, Token *tok)
{
	if (equal(tok, "+"))
		return cast(rest, tok->next);
	if (equal(tok, "-"))
		return new_unary(ND_NEG, cast(rest, tok->next), tok);
	if (equal(tok, "&")) {
		Node *lhs = cast(rest, tok->next);
		add_type(lhs);
		/* 复合字面量是 (初始化, 匿名变量) 这样的逗号表达式, 也可以取地址 */
		Node *target = lhs;
		while (target->kind == ND_COMMA)
			target = target->rhs;
		if (target->kind != ND_VAR && target->kind != ND_DEREF && target->kind != ND_MEMBER)
			error_tok(tok, "cannot take the address of an rvalue");
		return new_unary(ND_ADDR, lhs, tok);
	}
	if (equal(tok, "*")) {
		/* *函数 还是那个函数 (函数指示符) */
		Node *node = cast(rest, tok->next);
		add_type(node);
		if (node->ty->kind == TY_FUNC)
			return node;
		return new_unary(ND_DEREF, node, tok);
	}
	if (equal(tok, "!"))
		return new_unary(ND_NOT, cast(rest, tok->next), tok);
	if (equal(tok, "~"))
		return new_unary(ND_BITNOT, cast(rest, tok->next), tok);
	if (equal(tok, "++")) {
		Node *node = unary(rest, tok->next);
		check_lvalue(node, tok);
		return to_assign(new_add(node, new_num(1, tok), tok));
	}
	if (equal(tok, "--")) {
		Node *node = unary(rest, tok->next);
		check_lvalue(node, tok);
		return to_assign(new_sub(node, new_num(1, tok), tok));
	}
	return postfix(rest, tok);
}

/* struct-members = (declspec declarator ("," declarator)* ";")* */
static void struct_members(Token **rest, Token *tok, Type *ty)
{
	Member head = {0};
	Member *cur = &head;
	int idx = 0;
	while (!equal(tok, "}")) {
		VarAttr attr = {0};
		Type *basety = declspec(&tok, tok, &attr);
		bool first = true;

		/* 匿名的结构体/联合成员: struct { union { int a; char b; }; } */
		if ((basety->kind == TY_STRUCT || basety->kind == TY_UNION) && consume(&tok, tok, ";")) {
			Member *mem = xalloc(sizeof(Member));
			mem->ty = basety;
			mem->idx = idx++;
			mem->align = attr.align ? attr.align : mem->ty->align;
			cur = cur->next = mem;
			continue;
		}
		while (!consume(&tok, tok, ";")) {
			if (!first)
				tok = skip_decl_sep(tok);
			first = false;
			Member *mem = xalloc(sizeof(Member));
			mem->ty = declarator(&tok, tok, basety);
			mem->name = mem->ty->name;
			mem->tok = mem->ty->name_pos;
			mem->idx = idx++;
			mem->align = attr.align ? attr.align : mem->ty->align;
			if (equal(tok, ":"))
				error_tok(tok, "bit-fields are not supported");
			if (mem->ty->kind == TY_FUNC)
				error_tok(mem->tok, "a struct member cannot be a function");
			cur = cur->next = mem;
		}
	}
	/* 最后一个成员是不完整数组: 柔性数组成员 */
	if (cur != &head && cur->ty->kind == TY_ARRAY && cur->ty->array_len < 0) {
		cur->ty = array_of(cur->ty->base, 0);
		ty->is_flexible = true;
	}
	*rest = tok->next;
	ty->members = head.next;
}

static Type *struct_union_decl(Token **rest, Token *tok)
{
	Token *tag = NULL;
	tok = skip_attribute(tok);
	if (tok->kind == TK_IDENT) {
		tag = tok;
		tok = tok->next;
	}
	if (tag && !equal(tok, "{")) {
		*rest = tok;
		Type *ty2 = find_tag(tag);
		if (ty2)
			return ty2;
		/* 不完整类型 (前向声明), 之后可以补全 */
		Type *ty = struct_type();
		ty->size = -1;
		push_tag_scope(tag, ty);
		return ty;
	}
	tok = skip(tok, "{");
	Type *ty = struct_type();
	struct_members(rest, tok, ty);
	*rest = skip_attribute(*rest);
	ty->align = 1;
	if (tag) {
		/* 当前作用域里已经有同名的不完整类型: 原地补全, 这样之前的指针也能看到完整定义 */
		Type *ty2 = hashmap_get2(&scope->tags, tag->loc, tag->len);
		if (ty2) {
			*ty2 = *ty;
			return ty2;
		}
		push_tag_scope(tag, ty);
	}
	return ty;
}

static Type *struct_decl(Token **rest, Token *tok)
{
	Type *ty = struct_union_decl(rest, tok);
	ty->kind = TY_STRUCT;
	if (ty->size < 0)
		return ty;
	/* 依次排列成员, 每个按自己的对齐要求对齐 */
	int offset = 0;
	for (Member *mem = ty->members; mem; mem = mem->next) {
		if (mem->ty->size < 0)
			error_tok(mem->tok ? mem->tok : tok, "field has incomplete type");
		offset = align_to(offset, mem->align);
		mem->offset = offset;
		offset += mem->ty->size;
		if (ty->align < mem->align)
			ty->align = mem->align;
	}
	ty->size = align_to(offset, ty->align);
	return ty;
}

static Type *union_decl(Token **rest, Token *tok)
{
	Type *ty = struct_union_decl(rest, tok);
	ty->kind = TY_UNION;
	if (ty->size < 0)
		return ty;
	/* 所有成员都从偏移0开始, 大小取最大的成员 */
	for (Member *mem = ty->members; mem; mem = mem->next) {
		if (ty->align < mem->align)
			ty->align = mem->align;
		if (ty->size < mem->ty->size)
			ty->size = mem->ty->size;
	}
	ty->size = align_to(ty->size, ty->align);
	return ty;
}

/* 找成员; 匿名成员要往里找 */
static Member *get_struct_member(Type *ty, Token *tok)
{
	for (Member *mem = ty->members; mem; mem = mem->next) {
		if ((mem->ty->kind == TY_STRUCT || mem->ty->kind == TY_UNION) && !mem->name) {
			if (get_struct_member(mem->ty, tok))
				return mem;
			continue;
		}
		if (mem->name && mem->name->len == tok->len && sneq(mem->name->loc, tok->loc, tok->len))
			return mem;
	}
	return NULL;
}

static Node *struct_ref(Node *node, Token *tok)
{
	add_type(node);
	if (node->ty->kind != TY_STRUCT && node->ty->kind != TY_UNION)
		error_tok(node->tok, "request for member '%.*s' in something that is not a struct or union", tok->len, tok->loc);
	if (node->ty->size < 0)
		error_tok(node->tok, "use of incomplete struct type");
	Type *ty = node->ty;
	for (;;) {
		Member *mem = get_struct_member(ty, tok);
		if (!mem)
			error_tok(tok, "no member named '%.*s'", tok->len, tok->loc);
		node = new_unary(ND_MEMBER, node, tok);
		node->member = mem;
		if (mem->name)
			break;
		ty = mem->ty;
	}
	return node;
}

/* i++ 改写成 (typeof i)((i += 1) - 1) */
/*
	复合字面量 (struct point){1, 2}: 在函数里是一个匿名局部变量 (每次执行到这里重新初始化),
	在函数外是一个匿名全局变量
*/
static Node *compound_literal(Token **rest, Token *tok)
{
	Token *start = tok;
	Type *ty = typename(&tok, tok->next);
	tok = skip(tok, ")");
	if (!current_fn) {
		Obj *var = new_anon_gvar(ty);
		gvar_initializer(rest, tok, var);
		return new_var_node(var, start);
	}
	Obj *var = new_lvar("", ty);
	Node *init = lvar_initializer(rest, tok, var);
	return new_binary(ND_COMMA, init, new_var_node(var, start), start);
}

static Node *postfix(Token **rest, Token *tok)
{
	Node *node;
	if (equal(tok, "(") && is_typename(tok->next))
		node = compound_literal(&tok, tok);
	else
		node = primary(&tok, tok);
	for (;;) {
		if (equal(tok, "(")) {
			node = funcall(&tok, tok->next, node);
			continue;
		}
		if (equal(tok, "[")) {
			/* x[y] 就是 *(x+y) */
			Token *start = tok;
			Node *idx = expr(&tok, tok->next);
			tok = skip(tok, "]");
			node = new_unary(ND_DEREF, new_add(node, idx, start), start);
			continue;
		}
		if (equal(tok, ".")) {
			node = struct_ref(node, tok->next);
			tok = tok->next->next;
			continue;
		}
		if (equal(tok, "->")) {
			/* x->y 就是 (*x).y */
			node = new_unary(ND_DEREF, node, tok);
			node = struct_ref(node, tok->next);
			tok = tok->next->next;
			continue;
		}
		if (equal(tok, "++")) {
			check_lvalue(node, tok);
			node = new_inc_dec(node, tok, 1);
			tok = tok->next;
			continue;
		}
		if (equal(tok, "--")) {
			check_lvalue(node, tok);
			node = new_inc_dec(node, tok, -1);
			tok = tok->next;
			continue;
		}
		*rest = tok;
		return node;
	}
}

/* 函数调用: 检查参数个数, 把实参转换成形参的类型 */
static Node *funcall(Token **rest, Token *tok, Node *fn)
{
	add_type(fn);
	if (fn->ty->kind != TY_FUNC && (fn->ty->kind != TY_PTR || fn->ty->base->kind != TY_FUNC))
		error_tok(fn->tok, "called object is not a function or function pointer");
	Type *ty = (fn->ty->kind == TY_FUNC) ? fn->ty : fn->ty->base;
	Type *param_ty = ty->params;
	Node head = {0};
	Node *cur = &head;
	int nargs = 0;
	while (!equal(tok, ")")) {
		if (cur != &head)
			tok = skip(tok, ",");
		Node *arg = assign(&tok, tok);
		add_type(arg);
		if (!param_ty && !ty->is_variadic && ty->has_params)
			error_tok(arg->tok, "too many arguments to function");
		if (is_struct(arg->ty)) {
			if (param_ty && !is_compatible(arg->ty, param_ty))
				error_tok(arg->tok, "incompatible type for argument (expected '%s')", type_name(param_ty));
			/*
				不超过16字节的结构体放在寄存器里传递 (由codegen处理); 更大的先复制到调用者的临时变量里,
				实际传递的是这个副本的地址 (被调用的函数在开头再把它复制到自己的局部变量, 见function())
			*/
			if (passed_by_ref(arg->ty)) {
				Obj *tmp = new_lvar("", arg->ty);
				arg = new_binary(ND_COMMA, new_binary(ND_ASSIGN, new_var_node(tmp, arg->tok), arg, arg->tok),
						 new_unary(ND_ADDR, new_var_node(tmp, arg->tok), arg->tok), arg->tok);
				add_type(arg);
			}
			if (param_ty)
				param_ty = param_ty->next;
			cur = cur->next = arg;
			nargs++;
			continue;
		}
		if (param_ty) {
			arg = new_cast(arg, param_ty);
			param_ty = param_ty->next;
		} else if (arg->ty->kind == TY_ARRAY || arg->ty->kind == TY_FUNC) {
			arg = new_cast(arg, pointer_to(arg->ty->kind == TY_ARRAY ? arg->ty->base : arg->ty));
		} else if (arg->ty->kind == TY_FLOAT) {
			arg = new_cast(arg, ty_double);   /* 可变参数里的float提升成double */
		}
		cur = cur->next = arg;
		nargs++;
	}
	if (param_ty)
		error_tok(tok, "too few arguments to function");
	*rest = skip(tok, ")");
	Node *node = new_unary(ND_FUNCALL, fn, tok);
	/* 返回结构体的函数: 调用者准备一块接收返回值的临时变量 */
	if (is_struct(ty->return_ty)) {
		if (!current_fn)
			error_tok(fn->tok, "function call outside of a function");
		node->var = new_lvar("", ty->return_ty);
	}
	node->func_ty = ty;
	node->ty = ty->return_ty;
	node->args = head.next;
	node->val = nargs;
	return node;
}

static Node *primary(Token **rest, Token *tok)
{
	Token *start = tok;
	if (equal(tok, "(")) {
		if (equal(tok->next, "{"))
			error_tok(tok, "statement expressions are not supported");
		Node *node = expr(&tok, tok->next);
		*rest = skip(tok, ")");
		return node;
	}
	if (equal(tok, "sizeof") && equal(tok->next, "(") && is_typename(tok->next->next)) {
		Type *ty = typename(&tok, tok->next->next);
		*rest = skip(tok, ")");
		if (ty->size < 0)
			error_tok(start, "invalid application of 'sizeof' to an incomplete type");
		return new_ulong(ty->size, start);
	}
	if (equal(tok, "sizeof")) {
		Node *node = unary(rest, tok->next);
		add_type(node);
		if (node->ty->size < 0)
			error_tok(start, "invalid application of 'sizeof' to an incomplete type");
		return new_ulong(node->ty->size, tok);
	}
	if (equal(tok, "_Alignof") && equal(tok->next, "(") && is_typename(tok->next->next)) {
		Type *ty = typename(&tok, tok->next->next);
		*rest = skip(tok, ")");
		return new_ulong(ty->align, tok);
	}
	if (equal(tok, "_Alignof")) {
		Node *node = unary(rest, tok->next);
		add_type(node);
		return new_ulong(node->ty->align, tok);
	}
	if (equal(tok, "__builtin_va_start")) {
		/* 可变参数区的地址 (stdarg.h的va_start用它) */
		if (!current_fn || !current_fn->ty->is_variadic)
			error_tok(tok, "va_start used in a function with fixed arguments");
		tok = skip(tok->next, "(");
		*rest = skip(tok, ")");
		return new_node(ND_VA_START, start);
	}
	if (tok->kind == TK_IDENT) {
		VarScope *sc = find_var(tok);
		*rest = tok->next;
		if (sc) {
			if (sc->var) {
				sc->var->is_used = true;
				return new_var_node(sc->var, tok);
			}
			if (sc->enum_ty)
				return new_num(sc->enum_val, tok);
		}
		if (equal(tok->next, "("))
			error_tok(tok, "implicit declaration of function '%.*s' (missing #include?)", tok->len, tok->loc);
		error_tok(tok, "'%.*s' undeclared", tok->len, tok->loc);
	}
	if (tok->kind == TK_STR) {
		Obj *var = new_string_literal(tok->str, tok->ty);
		*rest = tok->next;
		return new_var_node(var, tok);
	}
	if (tok->kind == TK_NUM) {
		Node *node = new_num(tok->val, tok);
		node->fval = tok->fval;
		node->ty = tok->ty;
		*rest = tok->next;
		return node;
	}
	if (tok->kind == TK_EOF)
		error_tok(tok, "expected an expression before end of input");
	error_tok(tok, "expected an expression");
}

static Token *parse_typedef(Token *tok, Type *basety)
{
	bool first = true;
	while (!consume(&tok, tok, ";")) {
		if (!first)
			tok = skip_decl_sep(tok);
		first = false;
		Type *ty = declarator(&tok, tok, basety);
		if (!ty->name)
			error_tok(ty->name_pos, "typedef name omitted");
		push_scope(get_ident(ty->name))->type_def = ty;
	}
	return tok;
}

/* 大的结构体参数实际传来的是指针: 形参用一个隐藏名字的指针变量接收 */
static void create_param_lvars(Type *param)
{
	if (param) {
		create_param_lvars(param->next);
		if (!param->name)
			error_tok(param->name_pos, "parameter name omitted");
		if (passed_by_ref(param))
			new_lvar("", pointer_to(param));
		else
			new_lvar(get_ident(param->name), param);
	}
}

/* 函数结束时: 把goto和标号对应起来 */
static void resolve_goto_labels(void)
{
	for (Node *x = gotos; x; x = x->goto_next) {
		for (Node *y = labels; y; y = y->goto_next) {
			if (seq(x->label, y->label)) {
				x->unique_label = y->unique_label;
				break;
			}
		}
		if (x->unique_label == NULL)
			error_tok(x->tok->next, "label '%s' used but not defined", x->label);
	}
	gotos = labels = NULL;
}

/* 文件作用域里找已有的声明 (函数原型或extern声明) */
static Obj *find_global(char *name)
{
	VarScope *sc = hashmap_get(&scope->vars, name);
	if (sc && sc->var)
		return sc->var;
	return NULL;
}

static char *global_label(char *name, bool is_static)
{
	/* static对象只在本文件可见: 加上文件编号, 避免与其他文件 (例如libc.c) 的同名对象冲突 */
	return is_static ? format("%s.%d", name, file_id) : name;
}

static Token *function(Token *tok, Type *basety, VarAttr *attr)
{
	Type *ty = declarator(&tok, tok, basety);
	if (!ty->name)
		error_tok(ty->name_pos, "function name omitted");
	char *name_str = get_ident(ty->name);

	Obj *fn = find_global(name_str);
	if (fn) {
		if (!fn->is_function)
			error_tok(ty->name, "'%s' redeclared as a different kind of symbol", name_str);
		if (fn->is_definition && equal(tok, "{"))
			error_tok(ty->name, "redefinition of '%s'", name_str);
		if (!is_compatible(fn->ty, ty) && fn->ty->has_params && ty->has_params)
			error_tok(ty->name, "conflicting types for '%s'", name_str);
		if (ty->has_params || !fn->ty->has_params)
			fn->ty = ty;
		fn->is_static = fn->is_static || attr->is_static;
	} else {
		fn = new_gvar(name_str, ty);
		fn->is_function = true;
		fn->is_definition = false;
		fn->is_static = attr->is_static;
		fn->label = global_label(name_str, attr->is_static);
	}

	if (consume(&tok, tok, ";"))
		return tok;
	fn->is_definition = true;
	fn->ty = ty;

	current_fn = fn;
	locals = NULL;
	enter_scope();
	/* create_param_lvars先递归到最后一个形参, 所以locals链表恰好按声明顺序排列, 前n个就是形参 */
	create_param_lvars(ty->params);
	/* 返回大的结构体时, 隐藏的第0个参数是存放返回值的地址 */
	if (passed_by_ref(ty->return_ty))
		new_lvar("", pointer_to(ty->return_ty));
	fn->params = locals;

	/* 大的结构体参数: 在函数开头把调用者传来的副本复制到同名的局部变量 */
	Node copy_head = {0};
	Node *copy = &copy_head;
	Obj *pv = fn->params;
	if (passed_by_ref(ty->return_ty))
		pv = pv->next;
	for (Type *pt = ty->params; pt; pt = pt->next, pv = pv->next) {
		if (!passed_by_ref(pt))
			continue;
		Obj *local = new_lvar(get_ident(pt->name), pt);
		Node *assign = new_binary(ND_ASSIGN, new_var_node(local, pt->name),
					  new_unary(ND_DEREF, new_var_node(pv, pt->name), pt->name), pt->name);
		add_type(assign);
		copy = copy->next = new_unary(ND_EXPR_STMT, assign, pt->name);
	}

	tok = skip(tok, "{");
	/* __func__: 当前函数名 */
	Obj *func_name = new_string_literal(name_str, array_of(ty_char, (int)slen(name_str) + 1));
	push_scope("__func__")->var = func_name;
	push_scope("__FUNCTION__")->var = func_name;
	fn->body = compound_stmt(&tok, tok);
	if (copy_head.next) {
		copy->next = fn->body->body;
		fn->body->body = copy_head.next;
	}
	fn->locals = locals;
	leave_scope();
	resolve_goto_labels();
	current_fn = NULL;
	return tok;
}

static Token *global_variable(Token *tok, Type *basety, VarAttr *attr)
{
	bool first = true;
	while (!consume(&tok, tok, ";")) {
		if (!first)
			tok = skip_decl_sep(tok);
		first = false;
		Type *ty = declarator(&tok, tok, basety);
		if (!ty->name)
			error_tok(ty->name_pos, "variable name omitted");
		if (ty->kind == TY_VOID)
			error_tok(ty->name, "variable declared void");
		char *name = get_ident(ty->name);

		Obj *var = find_global(name);
		if (var) {
			if (var->is_function)
				error_tok(ty->name, "'%s' redeclared as a different kind of symbol", name);
			/* extern声明之后的定义, 或者补全数组长度 */
			if (var->ty->kind == TY_ARRAY && var->ty->array_len < 0)
				var->ty = ty;
			else if (!is_compatible(var->ty, ty) && !(ty->kind == TY_ARRAY && ty->array_len < 0))
				error_tok(ty->name, "conflicting types for '%s'", name);
		} else {
			var = new_gvar(name, ty);
			var->is_static = attr->is_static;
			var->label = global_label(name, attr->is_static);
			var->is_definition = false;
		}
		if (attr->align)
			var->align = attr->align;

		if (equal(tok, "=")) {
			if (var->init_data)
				error_tok(ty->name, "redefinition of '%s'", name);
			if (attr->is_extern)
				warn_tok(ty->name, "'%s' initialized and declared 'extern'", name);
			gvar_initializer(&tok, tok->next, var);
			var->is_definition = true;
			var->is_tentative = false;
		} else if (!attr->is_extern && !var->init_data) {
			var->is_definition = true;
			var->is_tentative = true;
		}
		if (var->is_definition && var->ty->size < 0)
			error_tok(ty->name, "variable '%s' has incomplete type", name);
	}
	return tok;
}

/* 往后看一下: 声明符之后是 '(' 吗 (区分函数和变量) */
static bool is_function(Token *tok)
{
	if (equal(tok, ";"))
		return false;
	Type dummy = {0};
	Type *ty = declarator(&tok, tok, &dummy);
	return ty->kind == TY_FUNC;
}

Obj *parse(Token *tok, int tu_id)
{
	globals = NULL;
	file_id = tu_id;
	/* 每个文件一个独立的文件作用域 */
	scope = xalloc(sizeof(Scope));

	while (tok->kind != TK_EOF) {
		if (equal(tok, "_Static_assert")) {
			tok = static_assert_decl(tok);
			continue;
		}
		if (equal(tok, ";")) {
			tok = tok->next;
			continue;
		}
		VarAttr attr = {0};
		Type *basety = declspec(&tok, tok, &attr);
		if (attr.is_typedef) {
			tok = parse_typedef(tok, basety);
			continue;
		}
		if (is_function(tok)) {
			tok = function(tok, basety, &attr);
			continue;
		}
		tok = global_variable(tok, basety, &attr);
	}

	/* 检查: 用到了但没有定义的static函数 */
	for (Obj *var = globals; var; var = var->next)
		if (var->is_function && var->is_static && !var->is_definition && var->is_used)
			error_tok(var->ty->name, "static function '%s' used but never defined", var->name);
	return globals;
}
