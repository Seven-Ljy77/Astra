/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	字符串格式化: format(v, "格式说明")、"..." % 参数、"...".format(参数)
*/
#include "py.h"

typedef struct Spec {
	uint32_t fill;             // 填充字符
	char align, sign, type, group;
	bool alt, zero;
	int64_t width, prec;       // prec为-1: 没有指定
} Spec;

static void parse_spec(Str *str, Spec *sp, Val v)
{
	const char *s = str->s, *e = s + str->len;
	*sp = (Spec){.fill = ' ', .prec = -1};
	int n = s < e ? utf8_len(s, e) : 0, dummy;
#define ALIGN(c) ((c) == '<' || (c) == '>' || (c) == '=' || (c) == '^')
	if (n && s + n < e && ALIGN(s[n])) {
		sp->fill = utf8_get(s, &dummy);
		sp->align = s[n];
		s += n + 1;
	} else if (s < e && ALIGN(*s)) {
		sp->align = *s++;
	}
	if (s < e && (*s == '+' || *s == '-' || *s == ' '))
		sp->sign = *s++;
	if (s < e && *s == '#')
		sp->alt = true, s++;
	if (s < e && *s == '0') {
		sp->zero = true, s++;
		if (!sp->align)
			sp->fill = '0', sp->align = IS(v, K_STR) ? '<' : '=';
	}
	for (; s < e && *s >= '0' && *s <= '9'; s++)
		if (sp->width < 100000000)
			sp->width = sp->width * 10 + *s - '0';
	if (s < e && (*s == ',' || *s == '_'))
		sp->group = *s++;
	if (s < e && *s == '.') {
		s++;
		if (s >= e || *s < '0' || *s > '9')
			raise(&e_ValueError, "Format specifier missing precision");
		for (sp->prec = 0; s < e && *s >= '0' && *s <= '9'; s++)
			if (sp->prec < 100000000)
				sp->prec = sp->prec * 10 + *s - '0';
	}
	if (s < e)
		sp->type = *s++;
	if (s < e)
		raise(&e_ValueError, "Invalid format specifier");
}

static void put_char(Buf *b, uint32_t c, int64_t n)
{
	char t[4];
	int k = utf8_put(t, c);
	while (n-- > 0)
		buf_put(b, t, k);
}

/* 按宽度对齐; head是符号与前缀, 填充可以放在它后面 ('='对齐) */
static Val pad(Spec *sp, const char *head, const char *s, size_t len, size_t nch, char dflt)
{
	Buf b = {0};
	char align = sp->align ? sp->align : dflt;
	int64_t space = sp->width - (int64_t)(nch + slen(head)), left;
	if (space < 0)
		space = 0;
	left = align == '<' ? 0 : align == '^' ? space / 2 : space;
	if (align == '=')
		buf_puts(&b, head);
	put_char(&b, sp->fill, left);
	if (align != '=')
		buf_puts(&b, head);
	buf_put(&b, s, len);
	put_char(&b, sp->fill, space - left);
	return buf_val(&b);
}

/* 整数部分每every位加一个分隔符, 不足minlen时前面补0 */
static void group_digits(Buf *out, const char *s, int64_t n, int64_t nint, char sep, int every, int64_t minlen)
{
	int64_t zeros = 0;
	while (nint + zeros + (nint + zeros - 1) / every + (n - nint) < minlen)
		zeros++;
	int64_t total = nint + zeros;
	for (int64_t i = 0; i < total; i++) {
		if (i && (total - i) % every == 0)
			buf_putc(out, sep);
		buf_putc(out, i < zeros ? '0' : s[i - zeros]);
	}
	buf_put(out, s + nint, n - nint);
}

static Val format_number(Spec *sp, Val v)
{
	Buf b = {0};
	char type = sp->type, head[4] = "";
	int nh = 0, every = 3;
	bool isint = !IS(v, K_FLOAT), neg = false, upper = false;
	if (isint && (type == 'e' || type == 'E' || type == 'f' || type == 'F' || type == 'g' || type == 'G' || type == '%'))
		v = mk_float(int_double(v)), isint = false;
	if (isint) {
		if (sp->prec >= 0)
			raise(&e_ValueError, "Precision not allowed in integer format specifier");
		if (type == 'c') {
			char t[4];
			return pad(sp, "", t, utf8_put(t, (uint32_t)int_val(v, "character")), 1, '<');
		}
		int base = type == 0 || type == 'd' || type == 'n' ? 10 : type == 'x' || type == 'X' ? 16 : type == 'o' ? 8 : type == 'b' ? 2 : 0;
		if (!base)
			raise(&e_ValueError, "Unknown format code '%c' for object of type '%s'", type, type_name(v));
		neg = int_sign(v) < 0;
		Val s = int_str(neg ? int_neg(v) : v, base);
		buf_str(&b, s);
		upper = type == 'X';
		every = base == 10 ? 3 : 4;
		if (neg || sp->sign == '+' || sp->sign == ' ')
			head[nh++] = neg ? '-' : sp->sign;
		if (sp->alt && base != 10)
			head[nh++] = '0', head[nh++] = type;
	} else {
		double d = AS(Float, v)->v;
		neg = dbits(d) >> 63 && !is_nan(d);
		if (neg)
			d = -d;
		if (neg || sp->sign == '+' || sp->sign == ' ')
			head[nh++] = neg ? '-' : sp->sign;
		int prec = sp->prec < 0 ? 6 : (int)sp->prec;
		switch (type) {
		case 'e': case 'E': float_format(&b, d, 'e', prec, sp->alt); break;
		case 'f': case 'F': float_format(&b, d, 'f', prec, sp->alt); break;
		case 'g': case 'G': case 'n': float_format(&b, d, 'g', prec, sp->alt); break;
		case '%':
			float_format(&b, d * 100, 'f', prec, sp->alt);
			buf_putc(&b, '%');
			break;
		case 0: {
			if (sp->prec < 0) {
				float_format(&b, d, 'r', 0, false);
				break;
			}
			/* 没有类型但有精度: 与g相似, 但定点形式时小数点后至少有一位 */
			Buf t = {0};
			float_format(&t, d, 'e', prec ? prec - 1 : 0, false);
			buf_putc(&t, 0);
			const char *x = t.s;
			while (*x && *x != 'e')
				x++;
			int ex = 0;
			if (*x) {
				bool en = x[1] == '-';
				for (x += 2; *x; x++)
					ex = ex * 10 + *x - '0';
				ex = en ? -ex : ex;
			}
			bool fixed = ex >= -4 && ex < (prec ? prec : 1) - 1;
			float_format(&b, d, 'g', prec, sp->alt);
			if (!fixed && !is_inf(d) && !is_nan(d) && d != 0) {
				bool has = false;
				for (size_t i = 0; i < b.n; i++)
					has |= b.s[i] == 'e';
				if (!has) { // 恰好在边界上: CPython用指数形式
					b.n = 0;
					float_format(&b, d, 'e', prec ? prec - 1 : 0, false);
					size_t m = 0;
					while (b.s[m] != 'e')
						m++;
					size_t k = m;
					bool dot = false;
					for (size_t i = 0; i < m; i++)
						dot |= b.s[i] == '.';
					while (dot && k > 0 && (b.s[k - 1] == '0' || b.s[k - 1] == '.'))
						if (b.s[--k] == '.')
							break;
					mcopy(b.s + k, b.s + m, b.n - m);
					b.n -= m - k;
				}
			} else if (fixed || d == 0) {
				bool dot = false;
				for (size_t i = 0; i < b.n; i++)
					dot |= b.s[i] == '.' || b.s[i] == 'e';
				if (!dot)
					buf_puts(&b, ".0");
			}
			break;
		}
		default: raise(&e_ValueError, "Unknown format code '%c' for object of type 'float'", type);
		}
		upper = type == 'E' || type == 'F' || type == 'G';
	}
	head[nh] = 0;
	if (upper)
		for (size_t i = 0; i < b.n; i++)
			if (b.s[i] >= 'a' && b.s[i] <= 'z')
				b.s[i] -= 32;
	if (sp->group) {
		int64_t ni = 0;
		while (ni < (int64_t)b.n && ((b.s[ni] >= '0' && b.s[ni] <= '9') || (every == 4 && b.s[ni] != '.')))
			ni++;
		Buf g = {0};
		group_digits(&g, b.s, b.n, ni, sp->group, every, sp->fill == '0' && sp->align == '=' ? sp->width - nh : 0);
		b = g;
	}
	return pad(sp, head, b.s, b.n, b.n, '>');
}

Val format_value(Val v, Str *spec)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, "__format__");
		if (f) {
			Val r = call1(f, (Val)spec);
			if (!IS(r, K_STR))
				raise(&e_TypeError, "__format__ must return a str, not %s", type_name(r));
			return r;
		}
	}
	if (spec->len == 0)
		return str_of(v);
	Spec sp;
	Kind k = KIND(v);
	if (k == K_INT || k == K_BOOL || k == K_FLOAT) {
		parse_spec(spec, &sp, v);
		return format_number(&sp, v);
	}
	if (k != K_STR)
		raise(&e_TypeError, "unsupported format string passed to %s.__format__", type_name(v));
	parse_spec(spec, &sp, v);
	if (sp.type && sp.type != 's')
		raise(&e_ValueError, "Unknown format code '%c' for object of type 'str'", sp.type);
	if (sp.align == '=')
		raise(&e_ValueError, "'=' alignment not allowed in string format specifier");
	if (sp.sign)
		raise(&e_ValueError, "Sign not allowed in string format specifier");
	Str *s = AS(Str, v);
	uint32_t n = sp.prec >= 0 && sp.prec < s->nch ? (uint32_t)sp.prec : s->nch;
	return pad(&sp, "", s->s, str_off(s, n), n, '<');
}

/* ---------------- "..." % 参数 ---------------- */

static Val index_val(Val v)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, "__index__");
		if (!f)
			f = find_special(v, "__int__");
		if (f)
			return call0(f);
	}
	return v;
}

Val str_percent(Str *fmt, Val args)
{
	Buf b = {0};
	const char *s = fmt->s, *e = s + fmt->len;
	size_t next = 0, n = IS(args, K_TUPLE) ? AS(Tuple, args)->n : 1;
	bool mapped = false;
#define ARG() (next < n ? (next++, IS(args, K_TUPLE) ? AS(Tuple, args)->a[next - 1] : args) : \
	(raise(&e_TypeError, "not enough arguments for format string"), (Val)0))
	while (s < e) {
		const char *p = s;
		while (p < e && *p != '%')
			p++;
		buf_put(&b, s, p - s);
		if (p >= e)
			break;
		s = p + 1;
		Val v = 0;
		if (s < e && *s == '(') {
			const char *k = ++s;
			int depth = 1;
			for (; s < e; s++)
				if ((*s == '(' && ++depth) || (*s == ')' && --depth == 0))
					break;
			if (!IS(args, K_DICT) && !TYPE(args)->user)
				raise(&e_TypeError, "format requires a mapping");
			v = get_item(args, mk_strn(k, s - k));
			mapped = true;
			s++;
		}
		Spec sp = {.fill = ' ', .prec = -1};
		bool left = false, zero = false;
		for (; s < e; s++) {
			if (*s == '-')
				left = true;
			else if (*s == '0')
				zero = true;
			else if (*s == '+' || *s == ' ')
				sp.sign = sp.sign == '+' ? '+' : *s;
			else if (*s == '#')
				sp.alt = true;
			else
				break;
		}
		if (s < e && *s == '*') {
			sp.width = int_val(ARG(), "width");
			if (sp.width < 0)
				left = true, sp.width = -sp.width;
			s++;
		} else {
			for (; s < e && *s >= '0' && *s <= '9'; s++)
				sp.width = sp.width * 10 + *s - '0';
		}
		if (s < e && *s == '.') {
			sp.prec = 0;
			if (++s < e && *s == '*')
				sp.prec = int_val(ARG(), "precision"), s++;
			else
				for (; s < e && *s >= '0' && *s <= '9'; s++)
					sp.prec = sp.prec * 10 + *s - '0';
		}
		while (s < e && (*s == 'l' || *s == 'h'))
			s++;
		if (s >= e)
			raise(&e_ValueError, "incomplete format");
		char c = *s++;
		if (c == '%') {
			buf_putc(&b, '%');
			continue;
		}
		if (!v)
			v = ARG();
		switch (c) {
		case 's': case 'r': case 'a': {
			Str *t = AS(Str, c == 's' ? str_of(v) : repr_of(v));
			uint32_t k = sp.prec >= 0 && sp.prec < t->nch ? (uint32_t)sp.prec : t->nch;
			sp.align = left ? '<' : '>';
			buf_str(&b, pad(&sp, "", t->s, str_off(t, k), k, '>'));
			break;
		}
		case 'c': {
			sp.align = left ? '<' : '>';
			if (IS(v, K_STR)) {
				if (AS(Str, v)->nch != 1)
					raise(&e_TypeError, "%%c requires int or char");
				buf_str(&b, pad(&sp, "", STR(v), AS(Str, v)->len, 1, '>'));
			} else {
				char t[4];
				buf_str(&b, pad(&sp, "", t, utf8_put(t, (uint32_t)int_val(v, "character")), 1, '>'));
			}
			break;
		}
		case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
		case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
			bool isint = c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 'o';
			v = index_val(v);
			if (!IS(v, K_INT) && !IS(v, K_BOOL) && !IS(v, K_FLOAT)) {
				if (isint)
					raise(&e_TypeError, "%%%c format: %s is required, not %s", c, c == 'x' || c == 'X' || c == 'o' ? "an integer" : "a real number", type_name(v));
				raise(&e_TypeError, "must be real number, not %s", type_name(v));
			}
			if (isint && IS(v, K_FLOAT)) {
				if (c == 'x' || c == 'X' || c == 'o')
					raise(&e_TypeError, "%%%c format: an integer is required, not float", c);
				v = int_from_double(AS(Float, v)->v);
			}
			sp.type = c == 'i' || c == 'u' ? 'd' : c;
			if (isint && sp.prec >= 0) { // 整数的精度: 最少的位数
				bool neg = int_sign(v) < 0;
				Str *t = AS(Str, int_str(neg ? int_neg(v) : v, c == 'o' ? 8 : c == 'x' || c == 'X' ? 16 : 10));
				Buf d = {0};
				buf_fill(&d, '0', sp.prec - (int64_t)t->len);
				buf_str(&d, (Val)t);
				char head[2] = {neg ? '-' : sp.sign, 0};
				sp.align = left ? '<' : '>';
				buf_str(&b, pad(&sp, head, d.s, d.n, d.n, '>'));
				break;
			}
			sp.align = left ? '<' : zero ? '=' : '>';
			if (zero && !left)
				sp.fill = '0';
			buf_str(&b, format_number(&sp, v));
			break;
		}
		default: raise(&e_ValueError, "unsupported format character '%c' (0x%x) at index %d", c, c, (int)(s - fmt->s - 1));
		}
	}
	if (!mapped && next < n && !(IS(args, K_DICT) || (n == 1 && !IS(args, K_TUPLE) && TYPE(args)->user)))
		raise(&e_TypeError, "not all arguments converted during string formatting");
	return buf_val(&b);
}

/* ---------------- str.format ---------------- */

typedef struct FmtArgs { int argc; Val *argv; Val kw; int next; } FmtArgs; // next: 自动编号

static Val do_format_str(const char *s, const char *e, FmtArgs *a, int depth);

static Val field_value(const char *s, const char *e, FmtArgs *a)
{
	const char *p = s;
	while (p < e && *p != '.' && *p != '[')
		p++;
	Val v;
	bool num = true, ok;
	for (const char *q = s; q < p; q++)
		num &= *q >= '0' && *q <= '9';
	if (num) {
		int64_t i = p == s ? a->next++ : SMV(int_parse(s, p - s, 10, &ok));
		if (i >= a->argc)
			raise(&e_IndexError, "Replacement index %d out of range for positional args tuple", (int)i);
		v = a->argv[i];
	} else {
		Val k = mk_strn(s, p - s);
		if (!a->kw)
			raise_val(&e_KeyError, k);
		v = get_item(a->kw, k);
	}
	while (p < e) {
		const char *q = p + 1;
		if (*p == '.') {
			while (q < e && *q != '.' && *q != '[')
				q++;
			v = get_attr(v, intern_str(AS(Str, mk_strn(p + 1, q - p - 1))));
			p = q;
		} else {
			while (q < e && *q != ']')
				q++;
			if (q >= e)
				raise(&e_ValueError, "Missing ']' in format string");
			Val i = int_parse(p + 1, q - p - 1, 10, &ok);
			v = get_item(v, ok ? i : mk_strn(p + 1, q - p - 1));
			p = q + 1;
		}
	}
	return v;
}

static Val do_format_str(const char *s, const char *e, FmtArgs *a, int depth)
{
	if (depth > 2)
		raise(&e_ValueError, "Max string recursion exceeded");
	Buf b = {0};
	while (s < e) {
		if (*s == '}') {
			if (s + 1 < e && s[1] == '}') {
				buf_putc(&b, '}');
				s += 2;
				continue;
			}
			raise(&e_ValueError, "Single '}' encountered in format string");
		}
		if (*s != '{') {
			buf_putc(&b, *s++);
			continue;
		}
		if (++s < e && *s == '{') {
			buf_putc(&b, *s++);
			continue;
		}
		const char *f = s;
		int nest = 1;
		const char *colon = NULL, *bang = NULL;
		bool sq = false;
		for (; s < e; s++) {
			if (*s == '[' && !colon)
				sq = true;
			else if (*s == ']')
				sq = false;
			else if (sq)
				continue;
			else if (*s == '{')
				nest++;
			else if (*s == '}' && --nest == 0)
				break;
			else if (*s == ':' && !colon && nest == 1)
				colon = s;
			else if (*s == '!' && !colon && !bang && nest == 1)
				bang = s;
		}
		if (s >= e)
			raise(&e_ValueError, f == e ? "Single '{' encountered in format string" : "expected '}' before end of string");
		Val v = field_value(f, bang ? bang : colon ? colon : s, a);
		if (bang)
			v = bang[1] == 'r' || bang[1] == 'a' ? repr_of(v) : str_of(v);
		Val spec = colon ? do_format_str(colon + 1, s, a, depth + 1) : mk_strn("", 0);
		buf_str(&b, format_value(v, AS(Str, spec)));
		s++;
	}
	return buf_val(&b);
}

Val str_format(Str *fmt, int argc, Val *argv, Val kw)
{
	FmtArgs a = {argc, argv, kw, 0};
	return do_format_str(fmt->s, fmt->s + fmt->len, &a, 1);
}
