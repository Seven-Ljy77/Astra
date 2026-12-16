/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 宏展开使用 Dave Prosser 的 C 预处理器算法（hideset），结构参考 chibicc（MIT License）的设计思路，没有复制其代码。
 */
/*
 * cpp.c: 预处理器 (直接在token链表上工作)
 *
 * 支持: #include "x" / <x>, #define (对象宏、函数宏、# 字符串化、## 拼接、可变参数 __VA_ARGS__),
 *       #undef, #if / #ifdef / #ifndef / #elif / #else / #endif (表达式里可以用 defined),
 *       #error, #warning, #pragma once, 预定义宏 __FILE__ __LINE__ __ASTRA_GCC__ 等
 *
 * 宏展开用"隐藏集"(hideset)防止无限递归: 每个由宏展开得到的token记住它是从哪些宏展开来的,
 * 这些宏不会在它身上再次展开 (Dave Prosser的算法, C标准委员会的参考实现思路)
 */
#include "gcc.h"

typedef struct MacroParam {
	struct MacroParam *next;
	char *name;
} MacroParam;

typedef struct MacroArg {
	struct MacroArg *next;
	char *name;
	bool is_va_args;
	Token *tok;
} MacroArg;

typedef Token *macro_handler_fn(Token *);

typedef struct Macro {
	char *name;
	bool is_objlike;
	MacroParam *params;
	char *va_args_name;
	Token *body;
	macro_handler_fn *handler;   // __FILE__ / __LINE__ 这样的动态宏
} Macro;

/* #if 嵌套 */
typedef struct CondIncl {
	struct CondIncl *next;
	enum { IN_THEN, IN_ELIF, IN_ELSE } ctx;
	Token *tok;
	bool included;
} CondIncl;

struct Hideset {
	Hideset *next;
	char *name;
};

static HashMap macros;
static CondIncl *cond_incl;
static HashMap pragma_once;
static Vec include_paths;
static int include_depth;

static Token *preprocess2(Token *tok);
static Macro *find_macro(Token *tok);

static bool is_hash(Token *tok)
{
	return tok->at_bol && equal(tok, "#");
}

/* 指令后面多余的token: 警告并跳过 */
static Token *skip_line(Token *tok)
{
	if (tok->at_bol)
		return tok;
	warn_tok(tok, "extra token");
	while (!tok->at_bol && tok->kind != TK_EOF)
		tok = tok->next;
	return tok;
}

static Token *copy_token(Token *tok)
{
	Token *t = xalloc(sizeof(Token));
	*t = *tok;
	t->next = NULL;
	return t;
}

static Token *new_eof(Token *tok)
{
	Token *t = copy_token(tok);
	t->kind = TK_EOF;
	t->len = 0;
	return t;
}

/* ---------------- 隐藏集 ---------------- */

static Hideset *new_hideset(char *name)
{
	Hideset *hs = xalloc(sizeof(Hideset));
	hs->name = name;
	return hs;
}

static Hideset *hideset_union(Hideset *hs1, Hideset *hs2)
{
	Hideset head = {0};
	Hideset *cur = &head;
	for (; hs1; hs1 = hs1->next)
		cur = cur->next = new_hideset(hs1->name);
	cur->next = hs2;
	return head.next;
}

static bool hideset_contains(Hideset *hs, char *s, int len)
{
	for (; hs; hs = hs->next)
		if ((int)slen(hs->name) == len && sneq(hs->name, s, len))
			return true;
	return false;
}

static Hideset *hideset_intersection(Hideset *hs1, Hideset *hs2)
{
	Hideset head = {0};
	Hideset *cur = &head;
	for (; hs1; hs1 = hs1->next)
		if (hideset_contains(hs2, hs1->name, (int)slen(hs1->name)))
			cur = cur->next = new_hideset(hs1->name);
	return head.next;
}

static Token *add_hideset(Token *tok, Hideset *hs)
{
	Token head = {0};
	Token *cur = &head;
	for (; tok; tok = tok->next) {
		Token *t = copy_token(tok);
		t->hideset = hideset_union(t->hideset, hs);
		cur = cur->next = t;
	}
	return head.next;
}

/* tok1 (以EOF结尾) 后面接上 tok2 */
static Token *append(Token *tok1, Token *tok2)
{
	if (tok1->kind == TK_EOF)
		return tok2;
	Token head = {0};
	Token *cur = &head;
	for (; tok1->kind != TK_EOF; tok1 = tok1->next)
		cur = cur->next = copy_token(tok1);
	cur->next = tok2;
	return head.next;
}

/* ---------------- 条件编译 ---------------- */

/* 跳过不成立的分支, 直到同一层的 #elif / #else / #endif */
static Token *skip_cond_incl2(Token *tok)
{
	while (tok->kind != TK_EOF) {
		if (is_hash(tok) && (equal(tok->next, "if") || equal(tok->next, "ifdef") || equal(tok->next, "ifndef"))) {
			tok = skip_cond_incl2(tok->next->next);
			continue;
		}
		if (is_hash(tok) && equal(tok->next, "endif"))
			return tok->next->next;
		tok = tok->next;
	}
	return tok;
}

static Token *skip_cond_incl(Token *tok)
{
	while (tok->kind != TK_EOF) {
		if (is_hash(tok) && (equal(tok->next, "if") || equal(tok->next, "ifdef") || equal(tok->next, "ifndef"))) {
			tok = skip_cond_incl2(tok->next->next);
			continue;
		}
		if (is_hash(tok) && (equal(tok->next, "elif") || equal(tok->next, "else") || equal(tok->next, "endif")))
			break;
		tok = tok->next;
	}
	return tok;
}

/* 复制到行尾, 结果以EOF结尾 */
static Token *copy_line(Token **rest, Token *tok)
{
	Token head = {0};
	Token *cur = &head;
	for (; !tok->at_bol && tok->kind != TK_EOF; tok = tok->next)
		cur = cur->next = copy_token(tok);
	cur->next = new_eof(tok);
	*rest = tok;
	return head.next;
}

static Token *new_num_token(int64_t val, Token *tmpl)
{
	char *buf = format("%ld\n", (long)val);
	Token *t = tokenize(new_file(tmpl->file->name, buf));
	return t;
}

/* #if 后面的表达式: 处理defined, 展开宏, 剩下的标识符当作0 */
static Token *read_const_expr(Token **rest, Token *tok)
{
	tok = copy_line(rest, tok);
	Token head = {0};
	Token *cur = &head;
	while (tok->kind != TK_EOF) {
		if (equal(tok, "defined")) {
			Token *start = tok;
			bool has_paren = consume(&tok, tok->next, "(");
			if (tok->kind != TK_IDENT)
				error_tok(start, "macro name must be an identifier");
			Macro *m = find_macro(tok);
			tok = tok->next;
			if (has_paren)
				tok = skip(tok, ")");
			cur = cur->next = new_num_token(m ? 1 : 0, start);
			continue;
		}
		cur = cur->next = tok;
		tok = tok->next;
	}
	cur->next = tok;
	return head.next;
}

/* #if 表达式求值 (只有整数, 运算按long进行) */
static Token *pp_tok;
static int64_t pp_cond(void);

static int64_t pp_primary(void)
{
	Token *t = pp_tok;
	if (equal(t, "(")) {
		pp_tok = t->next;
		int64_t v = pp_cond();
		pp_tok = skip(pp_tok, ")");
		return v;
	}
	if (t->kind == TK_NUM) {
		pp_tok = t->next;
		return t->val;
	}
	if (t->kind == TK_EOF)
		error_tok(t, "missing expression in #if");
	error_tok(t, "invalid token in #if expression");
}

static int64_t pp_unary(void)
{
	if (equal(pp_tok, "-")) { pp_tok = pp_tok->next; return -pp_unary(); }
	if (equal(pp_tok, "+")) { pp_tok = pp_tok->next; return pp_unary(); }
	if (equal(pp_tok, "!")) { pp_tok = pp_tok->next; return !pp_unary(); }
	if (equal(pp_tok, "~")) { pp_tok = pp_tok->next; return ~pp_unary(); }
	return pp_primary();
}

/* 二元运算的优先级, 越大越先结合; 0表示不是二元运算符 */
static int pp_prec(Token *t)
{
	static const struct { const char *op; int prec; } tbl[] = {
		{"*", 10}, {"/", 10}, {"%", 10}, {"+", 9}, {"-", 9}, {"<<", 8}, {">>", 8},
		{"<", 7}, {"<=", 7}, {">", 7}, {">=", 7}, {"==", 6}, {"!=", 6},
		{"&", 5}, {"^", 4}, {"|", 3}, {"&&", 2}, {"||", 1},
	};
	if (t->kind != TK_PUNCT)
		return 0;
	for (int i = 0; i < (int)(sizeof(tbl) / sizeof(*tbl)); i++)
		if (equal(t, tbl[i].op))
			return tbl[i].prec;
	return 0;
}

static int64_t pp_binary(int min_prec)
{
	int64_t lhs = pp_unary();
	for (;;) {
		Token *op = pp_tok;
		int prec = pp_prec(op);
		if (prec == 0 || prec < min_prec)
			return lhs;
		pp_tok = op->next;
		int64_t rhs = pp_binary(prec + 1);
		if (equal(op, "*")) lhs *= rhs;
		else if (equal(op, "/") || equal(op, "%")) {
			if (rhs == 0)
				error_tok(op, "division by zero in #if");
			lhs = equal(op, "/") ? lhs / rhs : lhs % rhs;
		}
		else if (equal(op, "+")) lhs += rhs;
		else if (equal(op, "-")) lhs -= rhs;
		else if (equal(op, "<<")) lhs = (int64_t)((uint64_t)lhs << (rhs & 63));
		else if (equal(op, ">>")) lhs >>= (rhs & 63);
		else if (equal(op, "<")) lhs = lhs < rhs;
		else if (equal(op, "<=")) lhs = lhs <= rhs;
		else if (equal(op, ">")) lhs = lhs > rhs;
		else if (equal(op, ">=")) lhs = lhs >= rhs;
		else if (equal(op, "==")) lhs = lhs == rhs;
		else if (equal(op, "!=")) lhs = lhs != rhs;
		else if (equal(op, "&")) lhs &= rhs;
		else if (equal(op, "^")) lhs ^= rhs;
		else if (equal(op, "|")) lhs |= rhs;
		else if (equal(op, "&&")) lhs = lhs && rhs;
		else if (equal(op, "||")) lhs = lhs || rhs;
	}
}

static int64_t pp_cond(void)
{
	int64_t c = pp_binary(1);
	if (equal(pp_tok, "?")) {
		pp_tok = pp_tok->next;
		int64_t a = pp_cond();
		pp_tok = skip(pp_tok, ":");
		int64_t b = pp_cond();
		return c ? a : b;
	}
	return c;
}

static int64_t eval_const_expr(Token **rest, Token *tok)
{
	Token *start = tok;
	Token *expr = read_const_expr(rest, tok->next);
	expr = preprocess2(expr);
	if (expr->kind == TK_EOF)
		error_tok(start, "no expression");
	/* 展开之后剩下的标识符一律当作0 */
	for (Token *t = expr; t->kind != TK_EOF; t = t->next) {
		if (t->kind == TK_IDENT) {
			Token *next = t->next;
			*t = *new_num_token(0, t);
			t->next = next;
		}
	}
	convert_pp_tokens(expr);
	for (Token *t = expr; t->kind != TK_EOF; t = t->next)
		if (t->kind == TK_NUM && is_flonum(t->ty))
			error_tok(t, "floating constant in preprocessor expression");
	pp_tok = expr;
	int64_t val = pp_cond();
	if (pp_tok->kind != TK_EOF)
		error_tok(pp_tok, "extra token in #if expression");
	return val;
}

static CondIncl *push_cond_incl(Token *tok, bool included)
{
	CondIncl *ci = xalloc(sizeof(CondIncl));
	ci->next = cond_incl;
	ci->ctx = IN_THEN;
	ci->tok = tok;
	ci->included = included;
	cond_incl = ci;
	return ci;
}

/* ---------------- 宏定义 ---------------- */

static Macro *find_macro(Token *tok)
{
	if (tok->kind != TK_IDENT)
		return NULL;
	return hashmap_get2(&macros, tok->loc, tok->len);
}

static Macro *add_macro(char *name, bool is_objlike, Token *body)
{
	Macro *m = xalloc(sizeof(Macro));
	m->name = name;
	m->is_objlike = is_objlike;
	m->body = body;
	hashmap_put(&macros, name, m);
	return m;
}

static MacroParam *read_macro_params(Token **rest, Token *tok, char **va_args_name)
{
	MacroParam head = {0};
	MacroParam *cur = &head;
	while (!equal(tok, ")")) {
		if (cur != &head)
			tok = skip(tok, ",");
		if (equal(tok, "...")) {
			*va_args_name = "__VA_ARGS__";
			*rest = skip(tok->next, ")");
			return head.next;
		}
		if (tok->kind != TK_IDENT)
			error_tok(tok, "expected a parameter name");
		if (equal(tok->next, "...")) {
			*va_args_name = xstrndup(tok->loc, tok->len);
			*rest = skip(tok->next->next, ")");
			return head.next;
		}
		MacroParam *m = xalloc(sizeof(MacroParam));
		m->name = xstrndup(tok->loc, tok->len);
		cur = cur->next = m;
		tok = tok->next;
	}
	*rest = tok->next;
	return head.next;
}

static void read_macro_definition(Token **rest, Token *tok)
{
	if (tok->kind != TK_IDENT)
		error_tok(tok, "macro name must be an identifier");
	char *name = xstrndup(tok->loc, tok->len);
	tok = tok->next;
	/* 名字后面紧跟'(' (中间没有空格) 才是函数宏 */
	if (!tok->has_space && equal(tok, "(")) {
		char *va_args_name = NULL;
		MacroParam *params = read_macro_params(&tok, tok->next, &va_args_name);
		Macro *m = add_macro(name, false, copy_line(rest, tok));
		m->params = params;
		m->va_args_name = va_args_name;
	} else {
		add_macro(name, true, copy_line(rest, tok));
	}
}

/* ---------------- 宏参数 ---------------- */

static MacroArg *read_macro_arg_one(Token **rest, Token *tok, bool read_rest)
{
	Token head = {0};
	Token *cur = &head;
	int level = 0;
	for (;;) {
		if (level == 0 && equal(tok, ")"))
			break;
		if (level == 0 && !read_rest && equal(tok, ","))
			break;
		if (tok->kind == TK_EOF)
			error_tok(tok, "premature end of input in macro arguments");
		if (equal(tok, "("))
			level++;
		else if (equal(tok, ")"))
			level--;
		cur = cur->next = copy_token(tok);
		tok = tok->next;
	}
	cur->next = new_eof(tok);
	MacroArg *arg = xalloc(sizeof(MacroArg));
	arg->tok = head.next;
	*rest = tok;
	return arg;
}

static MacroArg *read_macro_args(Token **rest, Token *tok, MacroParam *params, char *va_args_name)
{
	Token *start = tok;
	tok = tok->next->next;   /* 跳过宏名和'(' */
	MacroArg head = {0};
	MacroArg *cur = &head;
	MacroParam *pp = params;
	for (; pp; pp = pp->next) {
		if (cur != &head)
			tok = skip(tok, ",");
		cur = cur->next = read_macro_arg_one(&tok, tok, false);
		cur->name = pp->name;
	}
	if (va_args_name) {
		MacroArg *arg;
		if (equal(tok, ")")) {
			arg = xalloc(sizeof(MacroArg));
			arg->tok = new_eof(tok);
		} else {
			if (pp != params)
				tok = skip(tok, ",");
			arg = read_macro_arg_one(&tok, tok, true);
		}
		arg->name = va_args_name;
		arg->is_va_args = true;
		cur = cur->next = arg;
	} else if (pp) {
		error_tok(start, "too many arguments");
	}
	skip(tok, ")");
	*rest = tok;
	return head.next;
}

static MacroArg *find_arg(MacroArg *args, Token *tok)
{
	for (MacroArg *ap = args; ap; ap = ap->next)
		if (tok->len == (int)slen(ap->name) && sneq(tok->loc, ap->name, tok->len))
			return ap;
	return NULL;
}

/* 把token序列拼回源码文本 (字符串化与拼接时用) */
static char *join_tokens(Token *tok, Token *end)
{
	Buf b = {0};
	for (Token *t = tok; t != end && t->kind != TK_EOF; t = t->next) {
		if (t != tok && t->has_space)
			buf_putc(&b, ' ');
		buf_write(&b, t->loc, t->len);
	}
	buf_putc(&b, '\0');
	return b.data;
}

/* # 运算符: 参数变成字符串字面量 */
static Token *stringize(Token *hash, Token *arg)
{
	char *s = join_tokens(arg, NULL);
	Buf b = {0};
	buf_putc(&b, '"');
	for (char *p = s; *p; p++) {
		if (*p == '\\' || *p == '"')
			buf_putc(&b, '\\');
		buf_putc(&b, *p);
	}
	buf_puts(&b, "\"\n");
	buf_putc(&b, '\0');
	Token *t = tokenize(new_file(hash->file->name, b.data));
	t->has_space = hash->has_space;
	return t;
}

/* ## 运算符: 两个token拼成一个 */
static Token *paste(Token *lhs, Token *rhs)
{
	char *buf = format("%.*s%.*s\n", lhs->len, lhs->loc, rhs->len, rhs->loc);
	Token *tok = tokenize(new_file(lhs->file->name, buf));
	if (tok->next->kind != TK_EOF)
		error_tok(lhs, "pasting forms '%.*s', an invalid token", (int)slen(buf) - 1, buf);
	return tok;
}

/* 用实参替换宏体中的形参 */
static Token *subst(Token *tok, MacroArg *args)
{
	Token head = {0};
	Token *cur = &head;
	while (tok->kind != TK_EOF) {
		if (equal(tok, "#")) {
			MacroArg *arg = find_arg(args, tok->next);
			if (!arg)
				error_tok(tok->next, "'#' is not followed by a macro parameter");
			cur = cur->next = stringize(tok, arg->tok);
			tok = tok->next->next;
			continue;
		}
		if (equal(tok, "##")) {
			if (cur == &head)
				error_tok(tok, "'##' cannot appear at start of macro expansion");
			if (tok->next->kind == TK_EOF)
				error_tok(tok, "'##' cannot appear at end of macro expansion");
			MacroArg *arg = find_arg(args, tok->next);
			if (arg) {
				if (arg->tok->kind != TK_EOF) {
					*cur = *paste(cur, arg->tok);
					for (Token *t = arg->tok->next; t->kind != TK_EOF; t = t->next)
						cur = cur->next = copy_token(t);
				}
				tok = tok->next->next;
				continue;
			}
			*cur = *paste(cur, tok->next);
			tok = tok->next->next;
			continue;
		}
		MacroArg *arg = find_arg(args, tok);
		if (arg && equal(tok->next, "##")) {
			Token *rhs = tok->next->next;
			if (arg->tok->kind == TK_EOF) {
				MacroArg *arg2 = find_arg(args, rhs);
				if (arg2) {
					for (Token *t = arg2->tok; t->kind != TK_EOF; t = t->next)
						cur = cur->next = copy_token(t);
				} else {
					cur = cur->next = copy_token(rhs);
				}
				tok = rhs->next;
				continue;
			}
			for (Token *t = arg->tok; t->kind != TK_EOF; t = t->next)
				cur = cur->next = copy_token(t);
			tok = tok->next;
			continue;
		}
		if (arg) {
			/* 普通的形参: 先把实参完全展开 */
			Token *t = preprocess2(arg->tok);
			t->at_bol = tok->at_bol;
			t->has_space = tok->has_space;
			for (; t->kind != TK_EOF; t = t->next)
				cur = cur->next = copy_token(t);
			tok = tok->next;
			continue;
		}
		cur = cur->next = copy_token(tok);
		tok = tok->next;
	}
	cur->next = tok;
	return head.next;
}

/* 如果tok是宏, 展开它, 结果接在*rest前面并返回true */
static bool expand_macro(Token **rest, Token *tok)
{
	if (hideset_contains(tok->hideset, tok->loc, tok->len))
		return false;
	Macro *m = find_macro(tok);
	if (!m)
		return false;

	if (m->handler) {
		*rest = m->handler(tok);
		(*rest)->next = tok->next;
		(*rest)->origin = tok;   /* 与普通的宏展开一样, 记住它来自哪里 */
		return true;
	}

	if (m->is_objlike) {
		Hideset *hs = hideset_union(tok->hideset, new_hideset(m->name));
		Token *body = add_hideset(m->body, hs);
		for (Token *t = body; t->kind != TK_EOF; t = t->next)
			t->origin = tok;
		*rest = append(body, tok->next);
		(*rest)->at_bol = tok->at_bol;
		(*rest)->has_space = tok->has_space;
		return true;
	}

	/* 函数宏的名字后面不是'(': 当作普通标识符 */
	if (!equal(tok->next, "("))
		return false;
	Token *macro_token = tok;
	MacroArg *args = read_macro_args(&tok, tok, m->params, m->va_args_name);
	Token *rparen = tok;
	Hideset *hs = hideset_intersection(macro_token->hideset, rparen->hideset);
	hs = hideset_union(hs, new_hideset(m->name));
	Token *body = subst(m->body, args);
	body = add_hideset(body, hs);
	for (Token *t = body; t->kind != TK_EOF; t = t->next)
		t->origin = macro_token;
	*rest = append(body, tok->next);
	(*rest)->at_bol = macro_token->at_bol;
	(*rest)->has_space = macro_token->has_space;
	return true;
}

/* ---------------- #include ---------------- */

void cpp_add_include_path(const char *dir)
{
	vec_push(&include_paths, xstrdup(dir));
}

char *search_include_paths(const char *filename)
{
	for (int i = 0; i < include_paths.len; i++) {
		char *path = format("%s/%s", (char *)include_paths.data[i], filename);
		size_t len;
		if (os_read_file(path, &len))
			return path;
		/* Astra的/include只有一层: <sys/wait.h> 存放为 sys_wait.h */
		if (schr(filename, '/')) {
			char *flat = format("%s/%s", (char *)include_paths.data[i], filename);
			for (char *p = flat + slen(include_paths.data[i]) + 1; *p; p++)
				if (*p == '/')
					*p = '_';
			if (os_read_file(flat, &len))
				return flat;
		}
	}
	return NULL;
}

/* #include 的文件名: "foo.h" 或 <foo.h> 或展开成它们的宏 */
static char *read_include_filename(Token **rest, Token *tok, bool *is_dquote)
{
	if (tok->kind == TK_STR) {
		*is_dquote = true;
		*rest = skip_line(tok->next);
		return xstrndup(tok->loc + 1, tok->len - 2);
	}
	if (equal(tok, "<")) {
		Token *start = tok;
		for (; !equal(tok, ">"); tok = tok->next)
			if (tok->at_bol || tok->kind == TK_EOF)
				error_tok(tok, "expected '>'");
		*is_dquote = false;
		*rest = skip_line(tok->next);
		return join_tokens(start->next, tok);
	}
	if (tok->kind == TK_IDENT) {
		Token *tok2 = preprocess2(copy_line(rest, tok));
		Token *ignore;
		return read_include_filename(&ignore, tok2, is_dquote);
	}
	error_tok(tok, "expected a filename");
}

static Token *include_file(Token *tok, char *path, Token *filename_tok)
{
	if (hashmap_get(&pragma_once, path))
		return tok;
	if (++include_depth > 64)
		error_tok(filename_tok, "#include nested too deeply");
	Token *tok2 = tokenize_file(path);
	include_depth--;
	if (!tok2)
		error_tok(filename_tok, "%s: cannot open file", path);
	return append(tok2, tok);
}

static char *dirname_of(const char *path)
{
	char *slash = srchr(path, '/');
	if (!slash)
		return ".";
	if (slash == path)
		return "/";
	return xstrndup(path, slash - path);
}

/* ---------------- 主循环 ---------------- */

static Token *preprocess2(Token *tok)
{
	Token head = {0};
	Token *cur = &head;

	while (tok->kind != TK_EOF) {
		if (expand_macro(&tok, tok))
			continue;
		if (!is_hash(tok)) {
			cur = cur->next = tok;
			tok = tok->next;
			continue;
		}

		Token *start = tok;
		tok = tok->next;

		if (equal(tok, "include")) {
			bool is_dquote;
			char *filename = read_include_filename(&tok, tok->next, &is_dquote);
			char *path = NULL;
			if (filename[0] == '/') {
				path = filename;
			} else if (is_dquote) {
				char *p = format("%s/%s", dirname_of(start->file->name), filename);
				size_t len;
				if (os_read_file(p, &len))
					path = p;
			}
			if (!path)
				path = search_include_paths(filename);
			if (!path)
				error_tok(start->next->next, "%s: No such file or directory", filename);
			tok = include_file(tok, path, start->next->next);
			continue;
		}
		if (equal(tok, "define")) {
			read_macro_definition(&tok, tok->next);
			continue;
		}
		if (equal(tok, "undef")) {
			tok = tok->next;
			if (tok->kind != TK_IDENT)
				error_tok(tok, "macro name must be an identifier");
			hashmap_delete2(&macros, tok->loc, tok->len);
			tok = skip_line(tok->next);
			continue;
		}
		if (equal(tok, "if")) {
			int64_t val = eval_const_expr(&tok, tok);
			push_cond_incl(start, val != 0);
			if (!val)
				tok = skip_cond_incl(tok);
			continue;
		}
		if (equal(tok, "ifdef") || equal(tok, "ifndef")) {
			bool want = equal(tok, "ifdef");
			bool defined = find_macro(tok->next) != NULL;
			push_cond_incl(tok, defined == want);
			tok = skip_line(tok->next->next);
			if (defined != want)
				tok = skip_cond_incl(tok);
			continue;
		}
		if (equal(tok, "elif")) {
			if (!cond_incl || cond_incl->ctx == IN_ELSE)
				error_tok(start, "stray #elif");
			cond_incl->ctx = IN_ELIF;
			if (!cond_incl->included && eval_const_expr(&tok, tok))
				cond_incl->included = true;
			else
				tok = skip_cond_incl(tok);
			continue;
		}
		if (equal(tok, "else")) {
			if (!cond_incl || cond_incl->ctx == IN_ELSE)
				error_tok(start, "stray #else");
			cond_incl->ctx = IN_ELSE;
			tok = skip_line(tok->next);
			if (cond_incl->included)
				tok = skip_cond_incl(tok);
			continue;
		}
		if (equal(tok, "endif")) {
			if (!cond_incl)
				error_tok(start, "stray #endif");
			cond_incl = cond_incl->next;
			tok = skip_line(tok->next);
			continue;
		}
		if (equal(tok, "pragma")) {
			if (equal(tok->next, "once")) {
				hashmap_put(&pragma_once, tok->file->name, (void *)1);
				tok = skip_line(tok->next->next);
				continue;
			}
			do {
				tok = tok->next;
			} while (!tok->at_bol && tok->kind != TK_EOF);
			continue;
		}
		if (equal(tok, "line")) {
			do {
				tok = tok->next;
			} while (!tok->at_bol && tok->kind != TK_EOF);
			continue;
		}
		if (equal(tok, "error"))
			error_tok(tok, "#error %s", join_tokens(tok->next, NULL));
		if (equal(tok, "warning")) {
			Token *t = copy_line(&tok, tok->next);
			warn_tok(start, "#warning %s", join_tokens(t, NULL));
			continue;
		}
		/* 只有一个#的空指令 */
		if (tok->at_bol)
			continue;
		error_tok(tok, "invalid preprocessor directive");
	}
	cur->next = tok;
	return head.next;
}

/* ---------------- 预定义宏 ---------------- */

static Token *file_macro(Token *tmpl)
{
	while (tmpl->origin)
		tmpl = tmpl->origin;
	char *buf = format("\"%s\"\n", tmpl->file->name);
	return tokenize(new_file(tmpl->file->name, buf));
}

static Token *line_macro(Token *tmpl)
{
	while (tmpl->origin)
		tmpl = tmpl->origin;
	return new_num_token(tmpl->line_no, tmpl);
}

void cpp_define(const char *name, const char *value)
{
	char *buf = format("%s\n", value);
	Token *tok = tokenize(new_file("<built-in>", buf));
	add_macro(xstrdup(name), true, tok);
}

void cpp_undef(const char *name)
{
	hashmap_delete(&macros, name);
}

/* 每个编译单元开始时调用: 清空上一个文件定义的宏, 重新定义预定义宏 */
void cpp_init(void)
{
	macros = (HashMap){0};
	pragma_once = (HashMap){0};
	cond_incl = NULL;
	cpp_define("__ASTRA_GCC__", "1");
	cpp_define("__astra__", "1");
	cpp_define("__STDC__", "1");
	cpp_define("__STDC_VERSION__", "199901L");
	cpp_define("__STDC_HOSTED__", "1");
	cpp_define("__riscv", "1");
	cpp_define("__riscv_xlen", "64");
	cpp_define("__LP64__", "1");
	cpp_define("_LP64", "1");
	cpp_define("__CHAR_UNSIGNED__", "1");
	cpp_define("__SIZEOF_POINTER__", "8");
	cpp_define("__SIZEOF_LONG__", "8");
	cpp_define("__SIZEOF_INT__", "4");
	cpp_define("__SIZEOF_SHORT__", "2");
	cpp_define("__SIZEOF_LONG_LONG__", "8");
	add_macro("__FILE__", true, NULL)->handler = file_macro;
	add_macro("__LINE__", true, NULL)->handler = line_macro;
}

/* 相邻的字符串字面量拼成一个: "abc" "def" -> "abcdef" */
static void join_adjacent_string_literals(Token *tok)
{
	for (Token *t = tok; t->kind != TK_EOF;) {
		if (t->kind != TK_STR || t->next->kind != TK_STR) {
			t = t->next;
			continue;
		}
		Token *end = t->next;
		int len = t->ty->array_len - 1;
		while (end->kind == TK_STR) {
			len += end->ty->array_len - 1;
			end = end->next;
		}
		char *buf = xalloc(len + 1);
		int off = 0;
		for (Token *s = t; s != end; s = s->next) {
			mcopy(buf + off, s->str, s->ty->array_len - 1);
			off += s->ty->array_len - 1;
		}
		Token *joined = copy_token(t);
		joined->str = buf;
		joined->ty = array_of(ty_char, len + 1);
		joined->next = end;
		*t = *joined;
		t = end;
	}
}

Token *preprocess(Token *tok)
{
	tok = preprocess2(tok);
	if (cond_incl)
		error_tok(cond_incl->tok, "unterminated conditional directive");
	convert_pp_tokens(tok);
	join_adjacent_string_literals(tok);
	return tok;
}
