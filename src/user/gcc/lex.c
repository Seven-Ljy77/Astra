/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * lex.c: 词法分析 —— 把源文件切成token, 报错时定位到 文件:行:列
 *
 * 预处理之前, 数字是"预处理数字"(TK_PP_NUM), 关键字也还是标识符;
 * 预处理之后由convert_pp_tokens把它们转换成整数常量和关键字
 */
#include "gcc.h"

static Vec input_files;   // 所有读入过的源文件 (包括#include的), 编号就是下标
static File *cur_file;
static bool at_bol;
static bool has_space;

File **get_input_files(void)
{
	return (File **)input_files.data;
}

int file_count(void)
{
	return input_files.len;
}

/* ---------------- 报错 ---------------- */

/* 输出 "文件:行:列: 级别: 消息", 然后是出错的那一行和指向出错位置的^ */
static void verror_at(File *f, char *loc, const char *level, const char *fmt, va_list ap)
{
	char *line = loc;
	while (f->contents < line && line[-1] != '\n')
		line--;
	char *end = loc;
	while (*end && *end != '\n')
		end++;
	int line_no = 1;
	for (char *p = f->contents; p < line; p++)
		if (*p == '\n')
			line_no++;
	int col = (int)(loc - line) + 1;

	Buf b = {0};
	buf_printf(&b, "%s:%d:%d: %s: ", f->name, line_no, col, level);
	buf_vprintf(&b, fmt, ap);
	buf_printf(&b, "\n %5d | %.*s\n       | ", line_no, (int)(end - line), line);
	for (char *p = line; p < loc; p++)
		buf_putc(&b, *p == '\t' ? '\t' : ' ');
	buf_puts(&b, "^\n");
	os_write(2, b.data, b.len);
}

void error_at(File *f, char *loc, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror_at(f, loc, "error", fmt, ap);
	va_end(ap);
	os_exit(1);
}

void error_tok(Token *tok, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror_at(tok->file, tok->loc, "error", fmt, ap);
	va_end(ap);
	/* 宏展开出来的token: 再指出宏是在哪里被使用的 */
	for (Token *o = tok->origin; o; o = o->origin) {
		va_list ap2;
		va_start(ap2, fmt);
		verror_at(o->file, o->loc, "note", "in expansion of macro here", ap2);
		va_end(ap2);
	}
	os_exit(1);
}

void warn_tok(Token *tok, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	verror_at(tok->file, tok->loc, "warning", fmt, ap);
	va_end(ap);
}

/* ---------------- token操作 ---------------- */

bool equal(Token *tok, const char *op)
{
	return (int)slen(op) == tok->len && sneq(tok->loc, op, tok->len);
}

Token *skip(Token *tok, const char *op)
{
	if (!equal(tok, op)) {
		if (tok->kind == TK_EOF)
			error_tok(tok, "expected '%s' at end of input", op);
		error_tok(tok, "expected '%s' before '%.*s'", op, tok->len, tok->loc);
	}
	return tok->next;
}

bool consume(Token **rest, Token *tok, const char *str)
{
	if (equal(tok, str)) {
		*rest = tok->next;
		return true;
	}
	*rest = tok;
	return false;
}

static Token *new_token(TokenKind kind, char *start, char *end)
{
	Token *tok = xalloc(sizeof(Token));
	tok->kind = kind;
	tok->loc = start;
	tok->len = (int)(end - start);
	tok->file = cur_file;
	tok->at_bol = at_bol;
	tok->has_space = has_space;
	at_bol = has_space = false;
	return tok;
}

/* ---------------- 字符分类 ---------------- */

static bool is_alpha(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool is_alnum(char c)
{
	return is_alpha(c) || is_digit(c);
}

static int from_hex(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int read_punct(char *p)
{
	static const char *kw[] = {
		"<<=", ">>=", "...", "==", "!=", "<=", ">=", "->", "+=", "-=", "*=", "/=", "++", "--",
		"%=", "&=", "|=", "^=", "&&", "||", "<<", ">>", "##",
	};
	for (int i = 0; i < (int)(sizeof(kw) / sizeof(*kw)); i++)
		if (starts_with(p, kw[i]))
			return (int)slen(kw[i]);
	return (*p && schr("+-*/%&|^~!<>=?:;,.()[]{}#", *p)) ? 1 : 0;
}

/* ---------------- 字符和字符串字面量 ---------------- */

/* 读一个(可能带转义的)字符, *new_pos指向它之后 */
static int read_escaped_char(char **new_pos, char *p)
{
	if (*p >= '0' && *p <= '7') {
		int c = *p++ - '0';
		if (*p >= '0' && *p <= '7') {
			c = (c << 3) + (*p++ - '0');
			if (*p >= '0' && *p <= '7')
				c = (c << 3) + (*p++ - '0');
		}
		*new_pos = p;
		return c;
	}
	if (*p == 'x') {
		p++;
		if (from_hex(*p) < 0)
			error_at(cur_file, p, "invalid hex escape sequence");
		int c = 0;
		for (; from_hex(*p) >= 0; p++)
			c = (c << 4) + from_hex(*p);
		*new_pos = p;
		return c;
	}
	*new_pos = p + 1;
	switch (*p) {
	case 'a': return '\a';
	case 'b': return '\b';
	case 't': return '\t';
	case 'n': return '\n';
	case 'v': return '\v';
	case 'f': return '\f';
	case 'r': return '\r';
	case 'e': return 27;   // GNU扩展: ESC, 写终端控制序列时方便
	default: return *p;
	}
}

/* 返回结尾引号的位置; 同一行里找不到就返回NULL */
static char *literal_end(char *p, char quote)
{
	for (; *p != quote; p++) {
		if (*p == '\n' || *p == '\0')
			return NULL;
		if (*p == '\\' && p[1] != '\n' && p[1] != '\0')
			p++;
	}
	return p;
}

/*
	没有结尾引号的 ' 或 " 先当作一个单独的"游离"符号, 不立即报错:
	它可能在 #if 0 里 (例如注释性的文字 don't), 只有留到预处理之后才是错误 (见convert_pp_tokens)
*/
static Token *stray_quote(char *start)
{
	return new_token(TK_PUNCT, start, start + 1);
}

static Token *read_string_literal(char *start)
{
	char *end = literal_end(start + 1, '"');
	if (!end)
		return stray_quote(start);
	char *buf = xalloc(end - start);
	int len = 0;
	for (char *p = start + 1; p < end;) {
		if (*p == '\\')
			buf[len++] = (char)read_escaped_char(&p, p + 1);
		else
			buf[len++] = *p++;
	}
	Token *tok = new_token(TK_STR, start, end + 1);
	tok->ty = array_of(ty_char, len + 1);
	tok->str = buf;
	return tok;
}

static Token *read_char_literal(char *start)
{
	char *p = start + 1;
	char *end = literal_end(p, '\'');
	if (!end || end == p)
		return stray_quote(start);
	int c;
	if (*p == '\\')
		c = read_escaped_char(&p, p + 1);
	else
		c = (unsigned char)*p++;
	if (*p != '\'')
		error_at(cur_file, p, "unclosed char literal (multi-character constants are not supported)");
	Token *tok = new_token(TK_NUM, start, p + 1);
	tok->val = c;
	tok->ty = ty_int;
	return tok;
}

/* ---------------- 预处理数字 -> 整数或浮点常量 ---------------- */

static bool convert_pp_int(Token *tok)
{
	char *p = tok->loc;
	int base = 10;
	if ((p[0] == '0') && (p[1] == 'x' || p[1] == 'X') && from_hex(p[2]) >= 0) {
		p += 2;
		base = 16;
	} else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B') && (p[2] == '0' || p[2] == '1')) {
		p += 2;
		base = 2;
	} else if (p[0] == '0') {
		base = 8;
	}
	uint64_t val = 0;
	bool overflow = false;
	for (;; p++) {
		int d = from_hex(*p);
		if (d < 0 || d >= base)
			break;
		uint64_t nv = val * base + d;
		if (nv / base != val)
			overflow = true;
		val = nv;
	}

	/* 后缀 u / l / ll 的各种组合 */
	bool u = false, l = false;
	char *s = p;
	while (*s == 'u' || *s == 'U' || *s == 'l' || *s == 'L') {
		if (*s == 'u' || *s == 'U') {
			if (u)
				return false;
			u = true;
		} else {
			l = true;
		}
		s++;
	}
	if (s != tok->loc + tok->len)
		return false;
	if (overflow)
		warn_tok(tok, "integer constant is too large");

	/* 按C标准选择类型: 十进制无后缀的不会变成无符号 */
	Type *ty;
	if (base == 10) {
		if (u)
			ty = (l || val >> 32) ? ty_ulong : ty_uint;
		else
			ty = (l || val >> 31) ? ty_long : ty_int;
	} else {
		if (l && u)
			ty = ty_ulong;
		else if (l)
			ty = (val >> 63) ? ty_ulong : ty_long;
		else if (u)
			ty = (val >> 32) ? ty_ulong : ty_uint;
		else if (val >> 63)
			ty = ty_ulong;
		else if (val >> 32)
			ty = ty_long;
		else if (val >> 31)
			ty = ty_uint;
		else
			ty = ty_int;
	}
	tok->kind = TK_NUM;
	tok->val = (int64_t)val;
	tok->ty = ty;
	return true;
}

/* 1.5  .5  1e-3  1.5f  0x1.8p3 */
static bool convert_pp_float(Token *tok)
{
	union { uint64_t b; double d; } u64;
	union { uint32_t b; float f; } u32;
	bool hex = tok->loc[1] == 'x' || tok->loc[1] == 'X';
	char *end = tok->loc, *tail = tok->loc + tok->len;
	bool is_float = tail[-1] == 'f' || tail[-1] == 'F';
	if (!parse_float(tok->loc, &end, is_float, &u64.b))
		return false;
	/* 没有小数点也没有指数的是写错的整数, 例如 08 */
	bool point = false;
	for (char *p = tok->loc; p < end; p++)
		point |= schr(hex ? ".pP" : ".eE", *p) != NULL;
	if (!point)
		return false;
	if (end + 1 == tail && (*end == 'l' || *end == 'L'))
		error_tok(tok, "'long double' is not supported");
	if (end + is_float != tail)
		return false;
	if (is_float) {
		u32.b = (uint32_t)u64.b;
		u64.d = u32.f;   // float转成double总是精确的
	}
	if (u64.b == (uint64_t)0x7ff << 52)
		warn_tok(tok, "floating constant exceeds range of '%s'", is_float ? "float" : "double");
	tok->kind = TK_NUM;
	tok->fval = u64.d;
	tok->ty = is_float ? ty_float : ty_double;
	return true;
}

static bool is_keyword(Token *tok)
{
	static HashMap map;
	if (map.capacity == 0) {
		static const char *kw[] = {
			"return", "if", "else", "for", "while", "int", "sizeof", "char", "struct", "union",
			"short", "long", "void", "typedef", "_Bool", "enum", "static", "goto", "break",
			"continue", "switch", "case", "default", "extern", "_Alignof", "_Alignas", "do",
			"signed", "unsigned", "const", "volatile", "auto", "register", "restrict", "__restrict",
			"__restrict__", "_Noreturn", "inline", "__inline", "__inline__", "__attribute__",
			"float", "double", "_Complex", "__builtin_va_start", "_Static_assert",
		};
		for (int i = 0; i < (int)(sizeof(kw) / sizeof(*kw)); i++)
			hashmap_put(&map, kw[i], (void *)1);
	}
	return hashmap_get2(&map, tok->loc, tok->len) != NULL;
}

void convert_pp_tokens(Token *tok)
{
	for (Token *t = tok; t->kind != TK_EOF; t = t->next) {
		if (t->kind == TK_IDENT && is_keyword(t))
			t->kind = TK_KEYWORD;
		else if (t->kind == TK_PUNCT && (t->loc[0] == '"' || t->loc[0] == '\''))
			error_tok(t, "missing terminating %c character", t->loc[0]);
		else if (t->kind == TK_PP_NUM) {
			if (!convert_pp_int(t) && !convert_pp_float(t))
				error_tok(t, "invalid number '%.*s'", t->len, t->loc);
		}
	}
}

/* ---------------- 主循环 ---------------- */

/* 给每个token填上行号 (只在报错和__LINE__时用到, 但统一计算比较简单) */
static void add_line_numbers(Token *tok)
{
	char *p = cur_file->contents;
	int n = 1;
	do {
		if (p == tok->loc) {
			tok->line_no = n;
			tok = tok->next;
		}
		if (*p == '\n')
			n++;
	} while (*p++);
}

Token *tokenize(File *file)
{
	cur_file = file;
	char *p = file->contents;
	Token head = {0};
	Token *cur = &head;
	at_bol = true;
	has_space = false;

	while (*p) {
		/* 注释 */
		if (starts_with(p, "//")) {
			p += 2;
			while (*p && *p != '\n')
				p++;
			has_space = true;
			continue;
		}
		if (starts_with(p, "/*")) {
			char *q = p + 2;
			while (*q && !starts_with(q, "*/"))
				q++;
			if (!*q)
				error_at(file, p, "unclosed block comment");
			p = q + 2;
			has_space = true;
			continue;
		}
		/* 续行符: 反斜杠+换行当作空白 (宏定义可以写成多行) */
		if (p[0] == '\\' && p[1] == '\n') {
			p += 2;
			has_space = true;
			continue;
		}
		if (p[0] == '\\' && p[1] == '\r' && p[2] == '\n') {
			p += 3;
			has_space = true;
			continue;
		}
		if (*p == '\n') {
			p++;
			at_bol = true;
			has_space = false;
			continue;
		}
		if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || *p == '\v') {
			p++;
			has_space = true;
			continue;
		}
		/* 数字 (预处理数字的语法比较宽, 转换时再检查) */
		if (is_digit(*p) || (*p == '.' && is_digit(p[1]))) {
			char *q = p++;
			for (;;) {
				if (p[0] && p[1] && schr("eEpP", p[0]) && schr("+-", p[1]))
					p += 2;
				else if (is_alnum(*p) || *p == '.')
					p++;
				else
					break;
			}
			cur = cur->next = new_token(TK_PP_NUM, q, p);
			continue;
		}
		if (*p == '"') {
			cur = cur->next = read_string_literal(p);
			p += cur->len;
			continue;
		}
		if (*p == '\'') {
			cur = cur->next = read_char_literal(p);
			p += cur->len;
			continue;
		}
		if ((*p == 'L' || *p == 'u' || *p == 'U') && (p[1] == '"' || p[1] == '\''))
			error_at(file, p, "wide characters are not supported");
		if (is_alpha(*p)) {
			char *q = p;
			while (is_alnum(*p))
				p++;
			cur = cur->next = new_token(TK_IDENT, q, p);
			continue;
		}
		int n = read_punct(p);
		if (n) {
			cur = cur->next = new_token(TK_PUNCT, p, p + n);
			p += n;
			continue;
		}
		error_at(file, p, "invalid character");
	}
	cur = cur->next = new_token(TK_EOF, p, p);
	add_line_numbers(head.next);
	return head.next;
}

File *new_file(const char *name, char *contents)
{
	File *f = xalloc(sizeof(File));
	f->name = xstrdup(name);
	f->contents = contents;
	f->id = input_files.len;
	vec_push(&input_files, f);
	return f;
}

Token *tokenize_file(const char *path)
{
	size_t len;
	char *p = os_read_file(path, &len);
	if (!p)
		return NULL;
	/* 保证以换行结尾; 去掉UTF-8的BOM */
	if (len >= 3 && (unsigned char)p[0] == 0xef && (unsigned char)p[1] == 0xbb && (unsigned char)p[2] == 0xbf)
		p += 3, len -= 3;
	if (len == 0 || p[len - 1] != '\n') {
		char *q = xalloc(len + 2);
		mcopy(q, p, len);
		q[len] = '\n';
		p = q;
	}
	return tokenize(new_file(path, p));
}
