/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: 语法依据《Python语言参考》3.10。
 */
/*
	词法分析与语法分析: 源代码 -> 记号数组 -> 语法树 (递归下降)
	f字符串的表达式部分递归调用本文件的分析器
*/
#include "ast.h"

bool parse_incomplete;

void syntax_error(Str *file, int line, const char *fmt, ...)
{
	Buf b = {0};
	va_list ap;
	va_start(ap, fmt);
	buf_vfmt(&b, fmt, ap);
	va_end(ap);
	Val e = mk_exc(&e_SyntaxError, mk_tuple(1));
	AS(Tuple, AS(Exc, e)->args)->a[0] = buf_val(&b);
	set_attr(e, intern("filename"), (Val)file);
	set_attr(e, intern("lineno"), SM(line));
	throw(e);
}

void nodes_push(Nodes *l, Node *n)
{
	if (l->n >= l->cap) {
		int cap = l->cap * 2 + 2;
		Node **p = gc_alloc(cap * sizeof(Node *));
		mcopy(p, l->p, l->n * sizeof(Node *));
		l->p = p, l->cap = cap;
	}
	l->p[l->n++] = n;
}

/* ---------------- 词法分析 ---------------- */

enum { T_EOF, T_NL, T_INDENT, T_DEDENT, T_NAME, T_CONST, T_FSTR, T_OP };

typedef struct Tok {
	int kind, line;
	uint32_t op;      // T_OP: 各个字符依次放在低位到高位
	bool raw;         // T_FSTR: 是否rf""
	Val v;            // 名字、常量、f字符串的原文
} Tok;

typedef struct P {    // 分析器的状态
	const char *s, *e;
	int line;
	Str *file;
	Tok *t;
	int nt, cap, pos;
} P;

static Tok *push(P *p, int kind)
{
	if (p->nt >= p->cap) {
		int cap = p->cap * 2 + 64;
		Tok *t = gc_alloc(cap * sizeof(Tok));
		mcopy(t, p->t, p->nt * sizeof(Tok));
		p->t = t, p->cap = cap;
	}
	Tok *t = &p->t[p->nt++];
	t->kind = kind;
	t->line = p->line;
	return t;
}

static bool is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c & 0x80); }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }

/* 处理转义; fstr: 花括号留给f字符串的分析器 */
static Val unescape(P *p, const char *s, const char *e, int line)
{
	Buf b = {0};
	while (s < e) {
		if (*s != '\\') {
			const char *q = s;
			while (q < e && *q != '\\')
				q++;
			buf_put(&b, s, q - s);
			s = q;
			continue;
		}
		if (++s >= e) {
			buf_putc(&b, '\\');
			break;
		}
		char c = *s++;
		int nhex = 0;
		switch (c) {
		case '\n': break;
		case '\\': case '\'': case '"': buf_putc(&b, c); break;
		case 'n': buf_putc(&b, '\n'); break;
		case 't': buf_putc(&b, '\t'); break;
		case 'r': buf_putc(&b, '\r'); break;
		case 'a': buf_putc(&b, 7); break;
		case 'b': buf_putc(&b, 8); break;
		case 'f': buf_putc(&b, 12); break;
		case 'v': buf_putc(&b, 11); break;
		case 'x': nhex = 2; break;
		case 'u': nhex = 4; break;
		case 'U': nhex = 8; break;
		default:
			if (c >= '0' && c <= '7') {
				uint32_t v = c - '0';
				for (int i = 0; i < 2 && s < e && *s >= '0' && *s <= '7'; i++)
					v = v * 8 + (*s++ - '0');
				char t[4];
				buf_put(&b, t, utf8_put(t, v));
			} else {
				buf_putc(&b, '\\');
				buf_putc(&b, c);
			}
		}
		if (nhex) {
			uint32_t v = 0;
			for (int i = 0; i < nhex; i++, s++) {
				int d = s < e ? (is_digit(*s) ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'f' ? (*s | 32) - 'a' + 10 : -1) : -1;
				if (d < 0)
					syntax_error(p->file, line, "(unicode error) truncated \\%c escape", c);
				v = v * 16 + d;
			}
			if (v > 0x10ffff)
				syntax_error(p->file, line, "(unicode error) illegal Unicode character");
			char t[4];
			buf_put(&b, t, utf8_put(t, v));
		}
	}
	return buf_val(&b);
}

/* 字符串: p->s指向引号 */
static void lex_string(P *p, bool raw, bool fstr)
{
	char q = *p->s;
	int line = p->line;
	bool triple = p->e - p->s >= 3 && p->s[1] == q && p->s[2] == q;
	p->s += triple ? 3 : 1;
	const char *b = p->s;
	for (;; p->s++) {
		if (p->s >= p->e) {
			parse_incomplete = triple;
			syntax_error(p->file, line, triple ? "unterminated triple-quoted string literal" : "unterminated string literal");
		}
		if (*p->s == '\\' && p->s + 1 < p->e) {
			p->s++;
			if (*p->s == '\n')
				p->line++;
			continue;
		}
		if (*p->s == '\n') {
			if (!triple)
				syntax_error(p->file, line, "unterminated string literal");
			p->line++;
		}
		if (*p->s == q && (!triple || (p->e - p->s >= 3 && p->s[1] == q && p->s[2] == q)))
			break;
	}
	Tok *t = push(p, fstr ? T_FSTR : T_CONST);
	t->line = line;
	t->raw = raw;
	t->v = raw || fstr ? mk_strn(b, p->s - b) : unescape(p, b, p->s, line);
	p->s += triple ? 3 : 1;
}

static void lex_number(P *p)
{
	const char *s = p->s;
	bool flt = false, ok;
	if (*s == '0' && s + 1 < p->e && ((s[1] | 32) == 'x' || (s[1] | 32) == 'o' || (s[1] | 32) == 'b')) {
		s += 2;
		while (s < p->e && (is_digit(*s) || is_alpha(*s)))
			s++;
	} else {
		while (s < p->e && (is_digit(*s) || *s == '_'))
			s++;
		if (s < p->e && *s == '.') {
			flt = true;
			for (s++; s < p->e && (is_digit(*s) || *s == '_'); s++)
				;
		}
		if (s < p->e && (*s | 32) == 'e' && s + 1 < p->e && (is_digit(s[1]) || ((s[1] == '+' || s[1] == '-') && s + 2 < p->e && is_digit(s[2])))) {
			flt = true;
			for (s += 2; s < p->e && is_digit(*s); s++)
				;
		}
		if (s < p->e && (*s | 32) == 'j')
			syntax_error(p->file, p->line, "complex numbers are not supported");
		if (s < p->e && is_alpha(*s) && !(s[0] == 'i' || s[0] == 'a' || s[0] == 'o' || s[0] == 'e')) // 1if x else y 是合法的
			syntax_error(p->file, p->line, "invalid decimal literal");
	}
	Val v = flt ? mk_float(float_parse(p->s, s - p->s, &ok)) : int_parse(p->s, s - p->s, 0, &ok);
	if (!ok)
		syntax_error(p->file, p->line, "invalid number literal '%S'", mk_strn(p->s, s - p->s));
	push(p, T_CONST)->v = v;
	p->s = s;
}

static void lex(P *p)
{
	int indent[64], nind = 0, paren = 0;
	indent[0] = 0;
	static const char *const ops[] = {"**=", "//=", ">>=", "<<=", "...", "!=", "==", "<=", ">=", "->", "+=", "-=", "*=", "/=",
		"%=", "&=", "|=", "^=", ":=", "**", "//", "<<", ">>", "@=", NULL};
	bool bol = true;
	p->line = p->line ? p->line : 1;
	while (p->s < p->e) {
		if (bol && paren == 0) { // 行首: 缩进
			int col = 0;
			const char *s = p->s;
			for (; s < p->e && (*s == ' ' || *s == '\t' || *s == '\f'); s++)
				col = *s == '\t' ? (col / 8 + 1) * 8 : col + 1;
			p->s = s;
			if (s >= p->e)
				break;
			if (*s == '#' || *s == '\n' || *s == '\r') { // 空行与注释行不影响缩进
				while (p->s < p->e && *p->s != '\n')
					p->s++;
				if (p->s < p->e)
					p->s++, p->line++;
				continue;
			}
			if (col > indent[nind]) {
				if (nind >= 63)
					syntax_error(p->file, p->line, "too many levels of indentation");
				indent[++nind] = col;
				push(p, T_INDENT);
			}
			while (col < indent[nind]) {
				nind--;
				push(p, T_DEDENT);
				if (col > indent[nind]) {
					Val e = mk_exc(&e_IndentationError, mk_tuple(1));
					AS(Tuple, AS(Exc, e)->args)->a[0] = mk_str("unindent does not match any outer indentation level");
					set_attr(e, intern("filename"), (Val)p->file);
					set_attr(e, intern("lineno"), SM(p->line));
					throw(e);
				}
			}
			bol = false;
		}
		char c = *p->s;
		if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
			p->s++;
		} else if (c == '#') {
			while (p->s < p->e && *p->s != '\n')
				p->s++;
		} else if (c == '\n') {
			if (paren == 0) {
				push(p, T_NL);
				bol = true;
			}
			p->s++;
			p->line++;
		} else if (c == '\\' && p->s + 1 < p->e && p->s[1] == '\n') {
			p->s += 2;
			p->line++;
			if (p->s >= p->e)
				parse_incomplete = true;
		} else if (is_digit(c) || (c == '.' && p->s + 1 < p->e && is_digit(p->s[1]))) {
			lex_number(p);
		} else if (c == '"' || c == '\'') {
			lex_string(p, false, false);
		} else if (is_alpha(c)) {
			const char *s = p->s;
			while (s < p->e && (is_alpha(*s) || is_digit(*s)))
				s++;
			if (s - p->s <= 2 && s < p->e && (*s == '"' || *s == '\'')) { // 字符串前缀
				bool raw = false, f = false, good = true, bytes = false;
				for (const char *q = p->s; q < s; q++) {
					char x = *q | 32;
					raw |= x == 'r', f |= x == 'f', bytes |= x == 'b';
					good &= x == 'r' || x == 'f' || x == 'u' || x == 'b';
				}
				if (bytes)
					syntax_error(p->file, p->line, "bytes literals are not supported");
				if (good) {
					p->s = s;
					lex_string(p, raw, f);
					continue;
				}
			}
			push(p, T_NAME)->v = (Val)intern_str(AS(Str, mk_strn(p->s, s - p->s)));
			p->s = s;
		} else {
			int i = 0, n = 1;
			for (; ops[i]; i++) {
				n = slen(ops[i]);
				if (p->e - p->s >= n && mcmp(p->s, ops[i], n) == 0)
					break;
			}
			if (!ops[i]) {
				n = 1;
				bool ok = false;
				for (const char *q = "+-*/%@&|^~<>()[]{},:.;="; *q; q++)
					ok |= *q == c;
				if (!ok)
					syntax_error(p->file, p->line, "invalid character '%c'", c);
			}
			Tok *t = push(p, T_OP);
			for (int k = n - 1; k >= 0; k--)
				t->op = t->op << 8 | (unsigned char)p->s[k];
			p->s += n;
			if (c == '(' || c == '[' || c == '{') {
				if (++paren > 100)
					syntax_error(p->file, p->line, "too many nested parentheses");
			} else if ((c == ')' || c == ']' || c == '}') && paren > 0)
				paren--;
		}
	}
	if (paren > 0)
		parse_incomplete = true;
	if (p->nt && p->t[p->nt - 1].kind != T_NL)
		push(p, T_NL);
	while (nind-- > 0)
		push(p, T_DEDENT);
	push(p, T_EOF);
}

/* ---------------- 语法分析 ---------------- */

#define OP2(a, b) ((uint32_t)(a) | (uint32_t)(b) << 8)
#define OP3(a, b, c) (OP2(a, b) | (uint32_t)(c) << 16)

static Tok *cur(P *p) { return &p->t[p->pos]; }

static void bad(P *p) __attribute__((noreturn));
static void bad(P *p)
{
	Tok *t = cur(p);
	if (t->kind == T_EOF || (t->kind == T_NL && p->pos + 1 < p->nt && p->t[p->pos + 1].kind == T_EOF && parse_incomplete)) {
		parse_incomplete = true;
		syntax_error(p->file, t->line, "unexpected EOF while parsing");
	}
	parse_incomplete = false;
	if (t->kind == T_INDENT || t->kind == T_DEDENT)
		syntax_error(p->file, t->line, t->kind == T_INDENT ? "unexpected indent" : "expected an indented block");
	syntax_error(p->file, t->line, "invalid syntax");
}

static Node *mk(P *p, NodeKind k)
{
	Node *n = gc_alloc(sizeof(Node));
	n->kind = k;
	n->line = cur(p)->line;
	return n;
}

static bool at(P *p, uint32_t op) { return cur(p)->kind == T_OP && cur(p)->op == op; }
static bool eat(P *p, uint32_t op)
{
	if (!at(p, op))
		return false;
	p->pos++;
	return true;
}
static void expect(P *p, uint32_t op)
{
	if (!eat(p, op))
		bad(p);
}
static bool at_kw(P *p, const char *w) { return cur(p)->kind == T_NAME && seq(STR(cur(p)->v), w); }
static bool eat_kw(P *p, const char *w)
{
	if (!at_kw(p, w))
		return false;
	p->pos++;
	return true;
}

static bool is_keyword(const char *s)
{
	static const char *const kw[] = {"False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue",
		"def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is", "lambda",
		"nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield", NULL};
	for (int i = 0; kw[i]; i++)
		if (seq(kw[i], s))
			return true;
	return false;
}

static Val name(P *p)
{
	if (cur(p)->kind != T_NAME || is_keyword(STR(cur(p)->v)))
		bad(p);
	return p->t[p->pos++].v;
}

static Node *expr(P *p);
static Node *or_expr(P *p);
static Node *star_exprs(P *p);
static void block(P *p, Nodes *out);

static Node *bin(P *p, NodeKind k, int op, Node *a, Node *b)
{
	Node *n = mk(p, k);
	n->op = op, n->a = a, n->b = b, n->line = a->line;
	return n;
}

/* 表达式的开头吗 (用来判断逗号后面是否还有元素) */
static bool starts_expr(P *p)
{
	Tok *t = cur(p);
	if (t->kind == T_CONST || t->kind == T_FSTR)
		return true;
	if (t->kind == T_NAME) {
		const char *s = STR(t->v);
		return !is_keyword(s) || seq(s, "not") || seq(s, "lambda") || seq(s, "None") || seq(s, "True") || seq(s, "False") ||
			seq(s, "yield") || seq(s, "await");
	}
	return t->kind == T_OP && (t->op == '(' || t->op == '[' || t->op == '{' || t->op == '-' || t->op == '+' || t->op == '~' ||
		t->op == '*' || t->op == OP3('.', '.', '.'));
}

static void params(P *p, Nodes *out, uint32_t end, bool annot)
{
	int mode = P_NORMAL;
	bool dflt = false;
	while (!at(p, end)) {
		Node *n = mk(p, N_PARAM);
		n->op = mode;
		if (eat(p, '/')) {
			for (int i = 0; i < out->n; i++)
				out->p[i]->op = P_POSONLY;
			if (!eat(p, ','))
				break;
			continue;
		}
		if (eat(p, '*')) {
			mode = P_KWONLY;
			if (eat(p, ','))
				continue;
			n->op = P_VARARGS;
		} else if (eat(p, OP2('*', '*'))) {
			n->op = P_VARKW;
		}
		n->v = name(p);
		for (int i = 0; i < out->n; i++)
			if (out->p[i]->v == n->v)
				syntax_error(p->file, n->line, "duplicate argument '%S' in function definition", n->v);
		if (annot && eat(p, ':'))
			expr(p);
		if (n->op != P_VARARGS && n->op != P_VARKW) {
			if (eat(p, '='))
				n->a = expr(p);
			if (n->op == P_NORMAL) {
				if (dflt && !n->a)
					syntax_error(p->file, n->line, "non-default argument follows default argument");
				dflt |= n->a != NULL;
			}
		}
		nodes_push(out, n);
		if (!eat(p, ','))
			break;
	}
	expect(p, end);
}

static void comp_for(P *p, Nodes *out)
{
	while (at_kw(p, "for")) {
		Node *n = mk(p, N_COMPFOR);
		p->pos++;
		/* 目标: 逗号分隔的名字、属性、嵌套的元组 (不能用expr, 它会把in当作比较) */
		Node *t = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : or_expr(p);
		if (at(p, ',')) {
			Node *tu = mk(p, N_TUPLE);
			nodes_push(&tu->list, t);
			while (eat(p, ',') && !at_kw(p, "in"))
				nodes_push(&tu->list, eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : or_expr(p));
			t = tu;
		}
		n->a = t;
		if (!eat_kw(p, "in"))
			bad(p);
		extern Node *py_or_test(P *p);
		n->b = py_or_test(p);
		while (eat_kw(p, "if"))
			nodes_push(&n->list, py_or_test(p));
		nodes_push(out, n);
	}
}

static Node *slice(P *p)
{
	Node *n = mk(p, N_SLICE);
	if (!at(p, ':')) {
		Node *e = eat(p, '*') ? bin(p, N_STAR, 0, expr(p), NULL) : expr(p);
		if (!at(p, ':'))
			return e;
		n->a = e;
	}
	expect(p, ':');
	if (starts_expr(p))
		n->b = expr(p);
	if (eat(p, ':') && starts_expr(p))
		n->c = expr(p);
	return n;
}

static Node *fstring(P *p, Str *s, bool raw, int line);

static Node *atom(P *p)
{
	Tok *t = cur(p);
	Node *n;
	if (t->kind == T_CONST || t->kind == T_FSTR) {
		if (t->kind == T_CONST && !IS(t->v, K_STR)) {
			n = mk(p, N_CONST);
			n->v = t->v;
			p->pos++;
			return n;
		}
		/* 相邻的字符串拼接 */
		n = mk(p, N_FSTR);
		while (cur(p)->kind == T_FSTR || (cur(p)->kind == T_CONST && IS(cur(p)->v, K_STR))) {
			t = cur(p);
			if (t->kind == T_FSTR) {
				Node *f = fstring(p, AS(Str, t->v), t->raw, t->line);
				for (int i = 0; i < f->list.n; i++)
					nodes_push(&n->list, f->list.p[i]);
				if (f->list.n == 0)
					n->op = 1;
			} else {
				Node *c = mk(p, N_CONST);
				c->v = t->v;
				nodes_push(&n->list, c);
			}
			p->pos++;
		}
		Buf b = {0};
		for (int i = 0; i < n->list.n; i++) {
			if (n->list.p[i]->kind != N_CONST)
				return n;
			buf_str(&b, n->list.p[i]->v);
		}
		n->kind = N_CONST;
		n->v = buf_val(&b);
		return n;
	}
	if (t->kind == T_NAME) {
		const char *s = STR(t->v);
		if (seq(s, "None") || seq(s, "True") || seq(s, "False")) {
			n = mk(p, N_CONST);
			n->v = s[0] == 'N' ? None : BOOL(s[0] == 'T');
			p->pos++;
			return n;
		}
		n = mk(p, N_NAME);
		n->v = name(p);
		return n;
	}
	if (at(p, OP3('.', '.', '.'))) {
		n = mk(p, N_CONST);
		n->v = (Val)&ellipsis_obj;
		p->pos++;
		return n;
	}
	if (at(p, '(')) {
		n = mk(p, N_TUPLE);
		p->pos++;
		if (eat(p, ')'))
			return n;
		if (at_kw(p, "yield")) {
			n = star_exprs(p);
			expect(p, ')');
			return n;
		}
		Node *e = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p);
		if (at_kw(p, "for")) {
			n->kind = N_GENEXP;
			n->a = e;
			comp_for(p, &n->list);
			expect(p, ')');
			return n;
		}
		if (!at(p, ',')) {
			expect(p, ')');
			return e;
		}
		nodes_push(&n->list, e);
		while (eat(p, ',') && !at(p, ')'))
			nodes_push(&n->list, eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p));
		expect(p, ')');
		return n;
	}
	if (at(p, '[')) {
		n = mk(p, N_LIST);
		p->pos++;
		while (!at(p, ']')) {
			Node *e = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p);
			if (n->list.n == 0 && at_kw(p, "for")) {
				n->kind = N_LISTCOMP;
				n->a = e;
				comp_for(p, &n->list);
				break;
			}
			nodes_push(&n->list, e);
			if (!eat(p, ','))
				break;
		}
		expect(p, ']');
		return n;
	}
	if (at(p, '{')) {
		n = mk(p, N_DICT);
		p->pos++;
		while (!at(p, '}')) {
			if (eat(p, OP2('*', '*'))) {
				nodes_push(&n->list, NULL);
				nodes_push(&n->list, or_expr(p));
			} else {
				Node *k = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p);
				if (n->list.n == 0 && !at(p, ':'))
					n->kind = N_SET;
				if (n->kind == N_DICT) {
					expect(p, ':');
					Node *v = expr(p);
					if (n->list.n == 0 && at_kw(p, "for")) {
						n->kind = N_DICTCOMP;
						n->a = k, n->b = v;
						comp_for(p, &n->list);
						break;
					}
					nodes_push(&n->list, k);
					nodes_push(&n->list, v);
				} else {
					if (n->list.n == 0 && at_kw(p, "for")) {
						n->kind = N_SETCOMP;
						n->a = k;
						comp_for(p, &n->list);
						break;
					}
					nodes_push(&n->list, k);
				}
			}
			if (!eat(p, ','))
				break;
		}
		expect(p, '}');
		return n;
	}
	bad(p);
}

static void call_args(P *p, Nodes *out)
{
	while (!at(p, ')')) {
		Node *n = mk(p, N_KW);
		if (eat(p, '*')) {
			n->kind = N_STAR;
			n->a = expr(p);
		} else if (eat(p, OP2('*', '*'))) {
			n->kind = N_DSTAR;
			n->a = expr(p);
		} else if (cur(p)->kind == T_NAME && p->t[p->pos + 1].kind == T_OP && p->t[p->pos + 1].op == '=') {
			n->v = name(p);
			p->pos++;
			n->a = expr(p);
		} else {
			Node *e = expr(p);
			if (at_kw(p, "for")) {
				n->kind = N_GENEXP;
				n->a = e;
				comp_for(p, &n->list);
				e = n;
			}
			for (int i = 0; i < out->n; i++)
				if (out->p[i]->kind == N_KW || out->p[i]->kind == N_DSTAR)
					syntax_error(p->file, e->line, "positional argument follows keyword argument");
			n = e;
		}
		nodes_push(out, n);
		if (!eat(p, ','))
			break;
	}
	expect(p, ')');
}

static Node *postfix(P *p)
{
	if (at_kw(p, "await") || at_kw(p, "async"))
		syntax_error(p->file, cur(p)->line, "async/await is not supported");
	Node *e = atom(p);
	for (;;) {
		Node *n = mk(p, N_CALL);
		n->a = e;
		if (eat(p, '(')) {
			call_args(p, &n->list);
		} else if (eat(p, '.')) {
			n->kind = N_ATTR;
			if (cur(p)->kind != T_NAME)
				bad(p);
			n->v = p->t[p->pos++].v;
		} else if (eat(p, '[')) {
			n->kind = N_INDEX;
			n->b = slice(p);
			if (at(p, ',') || n->b->kind == N_STAR) {
				Node *t = mk(p, N_TUPLE);
				nodes_push(&t->list, n->b);
				while (eat(p, ',') && !at(p, ']'))
					nodes_push(&t->list, slice(p));
				n->b = t;
			}
			expect(p, ']');
		} else {
			return e;
		}
		e = n;
	}
}

static Node *unary(P *p);

static Node *power(P *p)
{
	Node *a = postfix(p);
	if (eat(p, OP2('*', '*')))
		return bin(p, N_BIN, B_POW, a, unary(p));
	return a;
}

static Node *unary(P *p)
{
	if (at(p, '-') || at(p, '+') || at(p, '~')) {
		Node *n = mk(p, N_UN);
		n->op = cur(p)->op;
		p->pos++;
		n->a = unary(p);
		if (n->op == '-' && n->a->kind == N_CONST && (IS(n->a->v, K_INT) || IS(n->a->v, K_FLOAT))) { // 负数常量
			n->kind = N_CONST;
			n->v = neg(n->a->v);
		}
		return n;
	}
	return power(p);
}

/* 二元运算符: 优先级从高到低 */
static int binary_op(P *p, int level)
{
	if (cur(p)->kind != T_OP)
		return -1;
	uint32_t o = cur(p)->op;
	switch (level) {
	case 0: return o == '*' ? B_MUL : o == '/' ? B_DIV : o == OP2('/', '/') ? B_FLOOR : o == '%' ? B_MOD : o == '@' ? B_MATMUL : -1;
	case 1: return o == '+' ? B_ADD : o == '-' ? B_SUB : -1;
	case 2: return o == OP2('<', '<') ? B_LSH : o == OP2('>', '>') ? B_RSH : -1;
	case 3: return o == '&' ? B_AND : -1;
	case 4: return o == '^' ? B_XOR : -1;
	default: return o == '|' ? B_OR : -1;
	}
}

static Node *binary(P *p, int level)
{
	if (level < 0)
		return unary(p);
	Node *a = binary(p, level - 1);
	for (int op; (op = binary_op(p, level)) >= 0;) {
		p->pos++;
		a = bin(p, N_BIN, op, a, binary(p, level - 1));
	}
	return a;
}

static Node *or_expr(P *p) { return binary(p, 5); }

static int cmp_op(P *p)
{
	Tok *t = cur(p);
	if (t->kind == T_OP) {
		switch (t->op) {
		case '<': return C_LT;
		case '>': return C_GT;
		case OP2('<', '='): return C_LE;
		case OP2('>', '='): return C_GE;
		case OP2('=', '='): return C_EQ;
		case OP2('!', '='): return C_NE;
		}
		return -1;
	}
	if (at_kw(p, "in"))
		return C_IN;
	if (at_kw(p, "is")) {
		if (p->t[p->pos + 1].kind == T_NAME && seq(STR(p->t[p->pos + 1].v), "not")) {
			p->pos++;
			return C_ISNOT;
		}
		return C_IS;
	}
	if (at_kw(p, "not") && p->t[p->pos + 1].kind == T_NAME && seq(STR(p->t[p->pos + 1].v), "in")) {
		p->pos++;
		return C_NOTIN;
	}
	return -1;
}

static Node *not_test(P *p)
{
	if (at_kw(p, "not")) {
		Node *n = mk(p, N_UN);
		p->pos++;
		n->op = '!';
		n->a = not_test(p);
		return n;
	}
	Node *a = or_expr(p), *n = NULL;
	for (int op; (op = cmp_op(p)) >= 0;) {
		p->pos++;
		if (!n) {
			n = mk(p, N_CMP);
			n->line = a->line;
			n->a = a;
		}
		/* 用一个N_CMP节点包住右侧的表达式, 记录运算符 */
		Node *r = mk(p, N_CMP);
		r->op = op;
		r->a = or_expr(p);
		nodes_push(&n->list, r);
	}
	return n ? n : a;
}

static Node *logic(P *p, const char *w, NodeKind k, Node *(*sub)(P *))
{
	Node *a = sub(p);
	if (!at_kw(p, w))
		return a;
	Node *n = mk(p, k);
	nodes_push(&n->list, a);
	while (eat_kw(p, w))
		nodes_push(&n->list, sub(p));
	return n;
}

static Node *and_test(P *p) { return logic(p, "and", N_AND, not_test); }
Node *py_or_test(P *p) { return logic(p, "or", N_OR, and_test); }

static Node *expr(P *p)
{
	Node *n;
	if (at_kw(p, "lambda")) {
		n = mk(p, N_LAMBDA);
		p->pos++;
		params(p, &n->params, ':', false);
		n->a = expr(p);
		return n;
	}
	if (at_kw(p, "yield"))
		return star_exprs(p);
	Node *a = py_or_test(p);
	if (at_kw(p, "if")) {
		n = mk(p, N_COND);
		p->pos++;
		n->b = a;
		n->a = py_or_test(p);
		if (!eat_kw(p, "else"))
			syntax_error(p->file, n->line, "expected 'else' after 'if' expression");
		n->c = expr(p);
		return n;
	}
	if (a->kind == N_NAME && at(p, OP2(':', '='))) {
		p->pos++;
		return bin(p, N_WALRUS, 0, a, expr(p));
	}
	return a;
}

/* 语句中的表达式: 允许不带括号的元组、带星号的元素、yield */
static Node *star_exprs(P *p)
{
	Node *n;
	if (at_kw(p, "yield")) {
		n = mk(p, N_YIELD);
		p->pos++;
		if (eat_kw(p, "from")) {
			n->kind = N_YIELDFROM;
			n->a = expr(p);
		} else if (starts_expr(p)) {
			n->a = star_exprs(p);
		}
		return n;
	}
	Node *e = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p);
	if (!at(p, ','))
		return e;
	n = mk(p, N_TUPLE);
	n->line = e->line;
	nodes_push(&n->list, e);
	while (eat(p, ',') && starts_expr(p))
		nodes_push(&n->list, eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : expr(p));
	return n;
}

/* ---------------- f字符串 ---------------- */

static Node *sub_expr(P *p, const char *s, size_t n, int line)
{
	P q = {.s = s, .e = s + n, .line = line, .file = p->file};
	/* 放进括号里, 这样换行不会结束表达式 */
	Buf b = {0};
	buf_putc(&b, '(');
	buf_put(&b, s, n);
	buf_putc(&b, ')');
	q.s = b.s, q.e = b.s + b.n;
	lex(&q);
	Node *e = star_exprs(&q);
	if (cur(&q)->kind != T_NL)
		syntax_error(p->file, line, "f-string: invalid syntax");
	return e;
}

/* 分析 [s,e): 交替的文字与{表达式}; spec: 正在分析格式说明, 遇到}结束 */
static Node *fstring_part(P *p, const char **ps, const char *e, bool raw, int line, bool spec)
{
	Node *n = mk(p, N_FSTR);
	const char *s = *ps;
	Buf text = {0};
	while (s < e) {
		if (*s == '{' && s + 1 < e && s[1] == '{' && !spec) {
			buf_putc(&text, '{');
			s += 2;
			continue;
		}
		if (*s == '}') {
			if (spec)
				break;
			if (s + 1 < e && s[1] == '}') {
				buf_putc(&text, '}');
				s += 2;
				continue;
			}
			syntax_error(p->file, line, "f-string: single '}' is not allowed");
		}
		if (*s != '{') {
			if (*s == '\\' && !raw && s + 1 < e)
				buf_putc(&text, *s++);
			buf_putc(&text, *s++);
			continue;
		}
		/* {表达式[=][!转换][:格式]} */
		const char *b = ++s;
		int depth = 0;
		char q = 0;
		for (; s < e; s++) {
			if (q) {
				if (*s == q)
					q = 0;
			} else if (*s == '\'' || *s == '"') {
				q = *s;
			} else if (*s == '(' || *s == '[' || *s == '{') {
				depth++;
			} else if (depth > 0 && (*s == ')' || *s == ']' || *s == '}')) {
				depth--;
			} else if (depth == 0 && (*s == '}' || *s == ':' || (*s == '!' && s + 1 < e && s[1] != '='))) {
				break;
			}
		}
		if (s >= e)
			syntax_error(p->file, line, "f-string: expecting '}'");
		const char *end = s;
		while (end > b && end[-1] == ' ')
			end--;
		Node *f = mk(p, N_FMT);
		f->line = line;
		bool debug = end > b && end[-1] == '=' && !(end - 1 > b && (end[-2] == '=' || end[-2] == '!' || end[-2] == '<' || end[-2] == '>'));
		if (debug) { // f"{x=}": 先输出 "x="
			buf_put(&text, b, s - b);
			end--;
		}
		const char *c = b;
		while (c < end && (*c == ' ' || *c == '\n'))
			c++;
		if (c == end)
			syntax_error(p->file, line, "f-string: empty expression not allowed");
		f->a = sub_expr(p, b, end - b, line);
		if (*s == '!') {
			f->op = s[1];
			s += 2;
		}
		if (s < e && *s == ':') {
			s++;
			f->b = fstring_part(p, &s, e, raw, line, true);
		} else if (debug && !f->op) {
			f->op = 'r';
		}
		if (s >= e || *s != '}')
			syntax_error(p->file, line, "f-string: expecting '}'");
		s++;
		if (text.n) {
			Node *t = mk(p, N_CONST);
			t->v = raw ? buf_val(&text) : unescape(p, text.s, text.s + text.n, line);
			nodes_push(&n->list, t);
			text.n = 0;
		}
		nodes_push(&n->list, f);
	}
	if (text.n) {
		Node *t = mk(p, N_CONST);
		t->v = raw ? buf_val(&text) : unescape(p, text.s, text.s + text.n, line);
		nodes_push(&n->list, t);
	}
	*ps = s;
	return n;
}

static Node *fstring(P *p, Str *s, bool raw, int line)
{
	const char *b = s->s;
	return fstring_part(p, &b, s->s + s->len, raw, line, false);
}

/* ---------------- 语句 ---------------- */

static int aug_op(P *p)
{
	if (cur(p)->kind != T_OP)
		return -1;
	switch (cur(p)->op) {
	case OP2('+', '='): return B_ADD;
	case OP2('-', '='): return B_SUB;
	case OP2('*', '='): return B_MUL;
	case OP2('/', '='): return B_DIV;
	case OP2('%', '='): return B_MOD;
	case OP2('&', '='): return B_AND;
	case OP2('|', '='): return B_OR;
	case OP2('^', '='): return B_XOR;
	case OP2('@', '='): return B_MATMUL;
	case OP3('/', '/', '='): return B_FLOOR;
	case OP3('*', '*', '='): return B_POW;
	case OP3('<', '<', '='): return B_LSH;
	case OP3('>', '>', '='): return B_RSH;
	}
	return -1;
}

static Val dotted(P *p)
{
	Buf b = {0};
	buf_str(&b, name(p));
	while (eat(p, '.'))
		buf_putc(&b, '.'), buf_str(&b, name(p));
	return (Val)intern_str(AS(Str, buf_val(&b)));
}

static Node *simple_stmt(P *p)
{
	Node *n = mk(p, N_PASS);
	if (eat_kw(p, "pass"))
		return n;
	if (eat_kw(p, "break"))
		return n->kind = N_BREAK, n;
	if (eat_kw(p, "continue"))
		return n->kind = N_CONTINUE, n;
	if (eat_kw(p, "return")) {
		n->kind = N_RETURN;
		if (starts_expr(p))
			n->a = star_exprs(p);
		return n;
	}
	if (eat_kw(p, "raise")) {
		n->kind = N_RAISE;
		if (starts_expr(p)) {
			n->a = expr(p);
			if (eat_kw(p, "from"))
				n->b = expr(p);
		}
		return n;
	}
	if (eat_kw(p, "global") || at_kw(p, "nonlocal")) {
		n->kind = N_GLOBAL;
		if (eat_kw(p, "nonlocal"))
			n->kind = N_NONLOCAL;
		do {
			Node *x = mk(p, N_NAME);
			x->v = name(p);
			nodes_push(&n->list, x);
		} while (eat(p, ','));
		return n;
	}
	if (eat_kw(p, "del")) {
		n->kind = N_DEL;
		do
			nodes_push(&n->list, or_expr(p));
		while (eat(p, ',') && starts_expr(p));
		return n;
	}
	if (eat_kw(p, "assert")) {
		n->kind = N_ASSERT;
		n->a = expr(p);
		if (eat(p, ','))
			n->b = expr(p);
		return n;
	}
	if (eat_kw(p, "import")) {
		n->kind = N_IMPORT;
		do {
			Node *x = mk(p, N_ALIAS);
			x->v = dotted(p);
			if (eat_kw(p, "as"))
				x->v2 = name(p);
			nodes_push(&n->list, x);
		} while (eat(p, ','));
		return n;
	}
	if (eat_kw(p, "from")) {
		n->kind = N_FROM;
		if (at(p, '.'))
			syntax_error(p->file, n->line, "relative imports are not supported");
		n->v = dotted(p);
		if (!eat_kw(p, "import"))
			bad(p);
		if (eat(p, '*'))
			return n;
		bool paren = eat(p, '(');
		do {
			if (paren && at(p, ')'))
				break;
			Node *x = mk(p, N_ALIAS);
			x->v = name(p);
			if (eat_kw(p, "as"))
				x->v2 = name(p);
			nodes_push(&n->list, x);
		} while (eat(p, ','));
		if (paren)
			expect(p, ')');
		return n;
	}
	Node *e = star_exprs(p);
	int op = aug_op(p);
	if (op >= 0) {
		p->pos++;
		return bin(p, N_AUG, op, e, star_exprs(p));
	}
	if (eat(p, ':')) {
		expr(p);
		return bin(p, N_ANN, 0, e, eat(p, '=') ? star_exprs(p) : NULL);
	}
	if (at(p, '=')) {
		n->kind = N_ASSIGN;
		while (eat(p, '=')) {
			nodes_push(&n->list, e);
			e = star_exprs(p);
		}
		n->a = e;
		return n;
	}
	n->kind = N_EXPR;
	n->a = e;
	return n;
}

static void simple_line(P *p, Nodes *out)
{
	do {
		if (cur(p)->kind == T_NL)
			break;
		nodes_push(out, simple_stmt(p));
	} while (eat(p, ';'));
	if (cur(p)->kind != T_NL)
		bad(p);
	p->pos++;
}

static void with_items(P *p, Node *n, int line, bool paren)
{
	n->kind = N_WITH;
	n->line = line;
	n->a = expr(p);
	if (eat_kw(p, "as")) {
		n->b = or_expr(p);
	}
	if (eat(p, ',') && !(paren && at(p, ')'))) {
		Node *in = mk(p, N_WITH);
		with_items(p, in, line, paren);
		nodes_push(&n->list, in);
		return;
	}
	if (paren)
		expect(p, ')');
	block(p, &n->list);
}

/* with (a as b, c as d): 括号里有as才是这种写法, 否则括号属于表达式 */
static bool with_paren(P *p)
{
	if (!at(p, '('))
		return false;
	int depth = 0;
	for (int i = p->pos; i < p->nt; i++) {
		Tok *t = &p->t[i];
		if (t->kind == T_OP && (t->op == '(' || t->op == '[' || t->op == '{'))
			depth++;
		if (t->kind == T_OP && (t->op == ')' || t->op == ']' || t->op == '}') && --depth == 0)
			return false;
		if (depth == 1 && t->kind == T_NAME && seq(STR(t->v), "as"))
			return true;
	}
	return false;
}

static void statement(P *p, Nodes *out)
{
	Node *n = mk(p, N_IF);
	if (eat_kw(p, "if")) {
		nodes_push(out, n);
	elif:
		n->a = expr(p);
		block(p, &n->list);
		if (at_kw(p, "elif")) {
			Node *e = mk(p, N_IF);
			p->pos++;
			nodes_push(&n->orelse, e);
			n = e;
			goto elif;
		}
		if (eat_kw(p, "else"))
			block(p, &n->orelse);
		return;
	}
	if (eat_kw(p, "while")) {
		n->kind = N_WHILE;
		n->a = expr(p);
		block(p, &n->list);
		if (eat_kw(p, "else"))
			block(p, &n->orelse);
		nodes_push(out, n);
		return;
	}
	if (at_kw(p, "for")) {
		n->kind = N_FOR;
		p->pos++;
		Node *t = eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : or_expr(p);
		if (at(p, ',')) {
			Node *tu = mk(p, N_TUPLE);
			nodes_push(&tu->list, t);
			while (eat(p, ',') && !at_kw(p, "in"))
				nodes_push(&tu->list, eat(p, '*') ? bin(p, N_STAR, 0, or_expr(p), NULL) : or_expr(p));
			t = tu;
		}
		n->a = t;
		if (!eat_kw(p, "in"))
			bad(p);
		n->b = star_exprs(p);
		block(p, &n->list);
		if (eat_kw(p, "else"))
			block(p, &n->orelse);
		nodes_push(out, n);
		return;
	}
	if (eat_kw(p, "try")) {
		n->kind = N_TRY;
		block(p, &n->list);
		while (at_kw(p, "except")) {
			Node *h = mk(p, N_HANDLER);
			p->pos++;
			if (!at(p, ':')) {
				h->a = expr(p);
				if (eat_kw(p, "as"))
					h->v = name(p);
			}
			block(p, &h->list);
			nodes_push(&n->handlers, h);
		}
		if (n->handlers.n && eat_kw(p, "else"))
			block(p, &n->orelse);
		if (eat_kw(p, "finally"))
			block(p, &n->final);
		else if (!n->handlers.n)
			syntax_error(p->file, cur(p)->line, "expected 'except' or 'finally' block");
		nodes_push(out, n);
		return;
	}
	if (eat_kw(p, "with")) {
		bool paren = with_paren(p);
		if (paren)
			p->pos++;
		with_items(p, n, n->line, paren);
		nodes_push(out, n);
		return;
	}
	Nodes deco = {0};
	while (eat(p, '@')) {
		nodes_push(&deco, expr(p));
		if (cur(p)->kind != T_NL)
			bad(p);
		p->pos++;
	}
	if (eat_kw(p, "def")) {
		n->kind = N_DEF;
		n->deco = deco;
		n->line = cur(p)->line;
		n->v = name(p);
		expect(p, '(');
		params(p, &n->params, ')', true);
		if (eat(p, OP2('-', '>')))
			expr(p);
		block(p, &n->list);
		nodes_push(out, n);
		return;
	}
	if (eat_kw(p, "class")) {
		n->kind = N_CLASS;
		n->deco = deco;
		n->v = name(p);
		if (eat(p, '('))
			call_args(p, &n->params);
		block(p, &n->list);
		nodes_push(out, n);
		return;
	}
	if (deco.n)
		bad(p);
	if (at_kw(p, "async"))
		syntax_error(p->file, cur(p)->line, "async/await is not supported");
	simple_line(p, out);
}

static void block(P *p, Nodes *out)
{
	if (!at(p, ':')) {
		if (cur(p)->kind == T_EOF)
			bad(p);
		parse_incomplete = false;
		syntax_error(p->file, cur(p)->line, at(p, '=') ? "invalid syntax. Maybe you meant '==' or ':=' instead of '='?" : "expected ':'");
	}
	p->pos++;
	if (cur(p)->kind != T_NL) {
		simple_line(p, out);
		return;
	}
	p->pos++;
	if (cur(p)->kind != T_INDENT) {
		if (cur(p)->kind == T_EOF)
			parse_incomplete = true;
		Val e = mk_exc(&e_IndentationError, mk_tuple(1));
		AS(Tuple, AS(Exc, e)->args)->a[0] = mk_str("expected an indented block");
		set_attr(e, intern("filename"), (Val)p->file);
		set_attr(e, intern("lineno"), SM(cur(p)->line));
		throw(e);
	}
	p->pos++;
	while (cur(p)->kind != T_DEDENT && cur(p)->kind != T_EOF)
		statement(p, out);
	if (cur(p)->kind == T_DEDENT)
		p->pos++;
}

Node *parse(const char *src, size_t len, Str *file, bool interactive)
{
	P p = {.s = src, .e = src + len, .file = file};
	parse_incomplete = false;
	lex(&p);
	Node *m = mk(&p, N_MODULE);
	while (cur(&p)->kind != T_EOF)
		statement(&p, &m->list);
	return m;
}
