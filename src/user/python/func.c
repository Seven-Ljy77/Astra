/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: random 使用公开的 MT19937 算法 (Matsumoto 与 Nishimura, 1998), 种子与取值方式与 CPython 相同, 所以同一个种子得到同样的序列。
 */
/*
	内置函数 (print、len、sorted ...) 与用C实现的模块 (math、sys、time、os、gc、_random)
	其他模块用Python编写, 放在 /usr/lib/python
*/
#include "py.h"

#define FN(name) static Val name(int argc, Val *a, Dict *kw)

/* ---------------- 标准输出 ---------------- */

static char obuf[4096];
static size_t olen;
static int otty = -1;

void out_flush(void)
{
	for (size_t i = 0; i < olen;) {
		long n = os_write(1, obuf + i, olen - i);
		if (n <= 0)
			break;
		i += n;
	}
	olen = 0;
}

void out_write(const char *s, size_t n)
{
	if (otty < 0)
		otty = os_isatty(1);
	bool nl = false;
	for (size_t i = 0; i < n; i++) {
		if (olen == sizeof(obuf))
			out_flush();
		obuf[olen++] = s[i];
		nl |= s[i] == '\n';
	}
	if (nl && otty)
		out_flush();
}

/* 标准错误按行缓冲 (Astra的/dev/stderr在每次写入前加上"ERROR: ", 一行分几次写会重复出现) */
static char ebuf[1024];
static size_t elen;

void err_flush(void)
{
	if (elen)
		os_write(2, ebuf, elen);
	elen = 0;
}

void print_error_text(const char *s, size_t n)
{
	out_flush();
	for (size_t i = 0; i < n; i++) {
		ebuf[elen++] = s[i];
		if (s[i] == '\n' || elen == sizeof(ebuf))
			err_flush();
	}
}

static Val kwarg(Dict *kw, const char *name)
{
	return kw ? dget(kw, name) : 0;
}

static void kw_only(Dict *kw, const char *fn, const char *const *names)
{
	uint32_t pos = 0;
	for (DEnt *e; kw && dict_next(kw, &pos, &e);) {
		int i = 0;
		while (names[i] && !seq(names[i], STR(e->k)))
			i++;
		if (!names[i])
			raise(&e_TypeError, "'%S' is an invalid keyword argument for %s()", e->k, fn);
	}
}

FN(f_print)
{
	static const char *const names[] = {"sep", "end", "file", "flush", NULL};
	kw_only(kw, "print", names);
	Val sep = kwarg(kw, "sep"), end = kwarg(kw, "end"), file = kwarg(kw, "file");
	if (sep == None)
		sep = 0;
	if (end == None)
		end = 0;
	Buf b = {0};
	for (int i = 0; i < argc; i++) {
		if (i)
			sep ? buf_str(&b, sep) : buf_putc(&b, ' ');
		buf_str(&b, str_of(a[i]));
	}
	end ? buf_str(&b, end) : buf_putc(&b, '\n');
	if (!file || file == None)
		file = get_attr(dget(G.modules, "sys"), lit("stdout"));
	if (IS(file, K_FILE) && AS(File, file)->fd == 1)
		out_write(b.s, b.n);
	else
		call1(get_attr(file, lit("write")), buf_val(&b));
	Val flush = kwarg(kw, "flush");
	if (flush && is_true(flush))
		out_flush();
	return None;
}

FN(f_input)
{
	if (argc)
		f_print(1, a, NULL), olen--; // 提示后面不换行
	out_flush();
	Val s = file_readline(AS(File, get_attr(dget(G.modules, "sys"), lit("stdin"))));
	uint32_t n = AS(Str, s)->len;
	if (n == 0)
		raise(&e_EOFError, "EOF when reading a line");
	return STR(s)[n - 1] == '\n' ? mk_strn(STR(s), n - 1) : s;
}

/* ---------------- 一般函数 ---------------- */

FN(f_len) { return mk_int(length(a[0])); }
FN(f_abs)
{
	Val f = find_special(a[0], "__abs__");
	if (f)
		return call0(f);
	if (IS(a[0], K_FLOAT))
		return mk_float(f_fabs(AS(Float, a[0])->v));
	if (!IS(a[0], K_INT) && !IS(a[0], K_BOOL))
		raise(&e_TypeError, "bad operand type for abs(): '%s'", type_name(a[0]));
	return int_sign(a[0]) < 0 ? int_neg(a[0]) : int_add(a[0], SM(0));
}

static Val minmax(int argc, Val *a, Dict *kw, bool max)
{
	static const char *const names[] = {"key", "default", NULL};
	const char *fn = max ? "max" : "min";
	kw_only(kw, fn, names);
	Val key = kwarg(kw, "key"), best = 0, bk = 0, x, it = 0;
	if (key == None)
		key = 0;
	if (argc == 0)
		raise(&e_TypeError, "%s expected at least 1 argument, got 0", fn);
	if (argc == 1)
		it = get_iter(a[0]);
	for (int i = 0; it ? iter_next(it, &x) : i < argc; i++) {
		if (!it)
			x = a[i];
		Val k = key ? call1(key, x) : x;
		if (!best || (max ? less(bk, k) : less(k, bk)))
			best = x, bk = k;
	}
	if (!best && !(best = kwarg(kw, "default")))
		raise(&e_ValueError, "%s() arg is an empty sequence", fn);
	return best;
}
FN(f_min) { return minmax(argc, a, kw, false); }
FN(f_max) { return minmax(argc, a, kw, true); }

FN(f_sum)
{
	Val it = get_iter(a[0]), x, s = NARG(1) ? a[1] : SM(0);
	if (IS(s, K_STR))
		raise(&e_TypeError, "sum() can't sum strings [use ''.join(seq) instead]");
	while (iter_next(it, &x))
		s = binop(B_ADD, s, x, false);
	return s;
}

FN(f_sorted)
{
	Val l = to_list(a[0]);
	list_sort(AS(List, l), NARG(1) ? a[1] : 0, NARG(2) && is_true(a[2]));
	return l;
}

static bool next_reversed(Iter *it, Val *v)
{
	if (it->i <= 0)
		return false;
	*v = get_item(it->a, mk_int(--it->i));
	return true;
}
FN(f_reversed)
{
	Val f = find_special(a[0], "__reversed__"), s = a[0];
	if (f)
		return call0(f);
	if (IS(s, K_DICT) || IS(s, K_VIEW))
		s = to_list(s);
	else if (!IS(s, K_LIST) && !IS(s, K_TUPLE) && !IS(s, K_STR) && !IS(s, K_RANGE) && !find_special(s, "__getitem__"))
		raise(&e_TypeError, "'%s' object is not reversible", type_name(s));
	Iter *it = mk_iter(next_reversed, s);
	it->i = length(s);
	return (Val)it;
}

static bool next_enumerate(Iter *it, Val *v)
{
	Val x;
	if (!iter_next(it->a, &x))
		return false;
	*v = mk_tuple2(it->b, x);
	it->b = int_add(it->b, SM(1));
	return true;
}
FN(f_enumerate)
{
	Iter *it = mk_iter(next_enumerate, get_iter(a[0]));
	it->b = NARG(1) ? a[1] : SM(0);
	return (Val)it;
}

static bool next_zip(Iter *it, Val *v)
{
	Tuple *src = AS(Tuple, it->a), *t = AS(Tuple, mk_tuple(src->n));
	if (src->n == 0)
		return false;
	for (size_t i = 0; i < src->n; i++)
		if (!iter_next(src->a[i], &t->a[i])) {
			if (it->b == True && i > 0)
				raise(&e_ValueError, "zip() argument %d is shorter than argument%s %d", (int)i + 1, i > 1 ? "s 1 -" : "", (int)i);
			Val x;
			for (size_t j = 1; it->b == True && j < src->n; j++)
				if (iter_next(src->a[j], &x))
					raise(&e_ValueError, "zip() argument %d is longer than argument%s %d", (int)j + 1, j > 1 ? "s 1 -" : "", (int)j);
			return false;
		}
	*v = (Val)t;
	return true;
}
static Val iters(int n, Val *a)
{
	Val t = mk_tuple(n);
	for (int i = 0; i < n; i++)
		AS(Tuple, t)->a[i] = get_iter(a[i]);
	return t;
}
FN(f_zip)
{
	Iter *it = mk_iter(next_zip, iters(argc, a));
	Val s = kwarg(kw, "strict");
	it->b = BOOL(s && is_true(s));
	return (Val)it;
}

static bool next_map(Iter *it, Val *v)
{
	Tuple *src = AS(Tuple, it->a);
	Val one, *x = &one;
	if (src->n > 1)
		x = gc_alloc(src->n * sizeof(Val));
	for (size_t i = 0; i < src->n; i++)
		if (!iter_next(src->a[i], &x[i]))
			return false;
	*v = call(it->b, src->n, x, NULL);
	return true;
}
FN(f_map)
{
	Iter *it = mk_iter(next_map, iters(argc - 1, a + 1));
	it->b = a[0];
	return (Val)it;
}

static bool next_filter(Iter *it, Val *v)
{
	while (iter_next(it->a, v))
		if (is_true(it->b == None ? *v : call1(it->b, *v)))
			return true;
	return false;
}
FN(f_filter)
{
	Iter *it = mk_iter(next_filter, get_iter(a[1]));
	it->b = a[0];
	return (Val)it;
}

FN(f_any)
{
	Val it = get_iter(a[0]), x;
	while (iter_next(it, &x))
		if (is_true(x))
			return True;
	return False;
}
FN(f_all)
{
	Val it = get_iter(a[0]), x;
	while (iter_next(it, &x))
		if (!is_true(x))
			return False;
	return True;
}

FN(f_chr)
{
	int64_t c = int_val(a[0], "character");
	if (c < 0 || c > 0x10ffff)
		raise(&e_ValueError, "chr() arg not in range(0x110000)");
	char t[4];
	return mk_strn(t, utf8_put(t, (uint32_t)c));
}
FN(f_ord)
{
	int n;
	if (!IS(a[0], K_STR))
		raise(&e_TypeError, "ord() expected string of length 1, but %s found", type_name(a[0]));
	if (AS(Str, a[0])->nch != 1)
		raise(&e_TypeError, "ord() expected a character, but string of length %d found", (int)AS(Str, a[0])->nch);
	return SM(utf8_get(STR(a[0]), &n));
}

static Val index_of(Val v)
{
	Val f = find_special(v, "__index__");
	if (f)
		v = call0(f);
	if (!IS(v, K_INT) && !IS(v, K_BOOL))
		raise(&e_TypeError, "'%s' object cannot be interpreted as an integer", type_name(v));
	return int_add(v, SM(0));
}
static Val radix(Val v, int base, const char *prefix)
{
	Buf b = {0};
	v = index_of(v);
	if (int_sign(v) < 0)
		buf_putc(&b, '-'), v = int_neg(v);
	buf_puts(&b, prefix);
	buf_str(&b, int_str(v, base));
	return buf_val(&b);
}
FN(f_hex) { return radix(a[0], 16, "0x"); }
FN(f_oct) { return radix(a[0], 8, "0o"); }
FN(f_bin) { return radix(a[0], 2, "0b"); }

FN(f_round)
{
	Val v = a[0], f = find_special(v, "__round__");
	bool nd = NARG(1) && a[1] != None;
	if (f)
		return call(f, nd, a + 1, NULL);
	if (IS(v, K_FLOAT)) {
		double d = AS(Float, v)->v;
		if (!nd) { // 四舍六入五成双
			double r = f_floor(d), x = d - r;
			if (is_nan(d) || is_inf(d))
				return int_from_double(d);
			if (x > 0.5 || (x == 0.5 && f_fmod(r, 2) != 0))
				r += 1;
			return int_from_double(r);
		}
		int64_t n = int_val(a[1], "ndigits");
		if (is_nan(d) || is_inf(d) || n > 330)
			return v;
		if (n < -310)
			return mk_float(d * 0.0);
		Buf b = {0};
		bool ok;
		if (n < 0) { // 先变成整数再舍入到10的幂
			Val p = int_pow(SM(10), SM(-n), 0), q, r, t = int_from_double(d);
			bool frac = f_trunc(d) != d;
			int_divmod(t, p, &q, &r);
			int c = int_cmp(int_add(r, r), p);
			if (c == 0 && frac)
				c = d > 0 ? 1 : -1;
			int_divmod(q, SM(2), &t, &r);
			if (c > 0 || (c == 0 && r == SM(1)))
				q = int_add(q, SM(1));
			double z = int_double(int_mul(q, p));
			return mk_float(z == 0 && d < 0 ? -0.0 : z);
		}
		float_format(&b, d, 'f', (int)n, false);
		return mk_float(float_parse(b.s, b.n, &ok));
	}
	if (!IS(v, K_INT) && !IS(v, K_BOOL))
		raise(&e_TypeError, "type %s doesn't define __round__ method", type_name(v));
	if (!nd || int_sign(a[1]) >= 0)
		return int_add(v, SM(0));
	Val p = int_pow(SM(10), int_neg(a[1]), 0), q, r, t, u;
	int_divmod(v, p, &q, &r);
	int c = int_cmp(int_add(r, r), p);
	int_divmod(q, SM(2), &t, &u);
	if (c > 0 || (c == 0 && u == SM(1)))
		q = int_add(q, SM(1));
	return int_mul(q, p);
}

FN(f_power)
{
	if (!NARG(2) || a[2] == None)
		return binop(B_POW, a[0], a[1], false);
	Val b = index_of(a[0]), e = index_of(a[1]), m = index_of(a[2]);
	if (m == SM(0))
		raise(&e_ValueError, "pow() 3rd argument cannot be 0");
	if (int_sign(e) < 0) { // 先用扩展欧几里得求逆元
		Val r0 = m, r1, x0 = SM(0), x1 = SM(1), q, r;
		int_divmod(b, m, &q, &r1);
		while (r1 != SM(0)) {
			int_divmod(r0, r1, &q, &r);
			Val t = int_sub(x0, int_mul(q, x1));
			r0 = r1, r1 = r, x0 = x1, x1 = t;
		}
		if (r0 != SM(1) && r0 != SM(-1))
			raise(&e_ValueError, "base is not invertible for the given modulus");
		b = r0 == SM(1) ? x0 : int_neg(x0);
		e = int_neg(e);
	}
	return int_pow(b, e, m);
}

FN(f_divmod)
{
	Val f = find_special(a[0], "__divmod__"), q, r;
	if (f)
		return call1(f, a[1]);
	if (IS(a[0], K_INT) && IS(a[1], K_INT)) {
		int_divmod(a[0], a[1], &q, &r);
		return mk_tuple2(q, r);
	}
	q = binop(B_FLOOR, a[0], a[1], false);
	return mk_tuple2(q, binop(B_MOD, a[0], a[1], false));
}

FN(f_isinstance) { return BOOL(is_instance(a[0], a[1])); }
FN(f_issubclass)
{
	if (!IS(a[0], K_TYPE))
		raise(&e_TypeError, "issubclass() arg 1 must be a class");
	if (IS(a[1], K_TUPLE)) {
		for (size_t i = 0; i < AS(Tuple, a[1])->n; i++) {
			Val b[2] = {a[0], AS(Tuple, a[1])->a[i]};
			if (f_issubclass(2, b, NULL) == True)
				return True;
		}
		return False;
	}
	if (!IS(a[1], K_TYPE))
		raise(&e_TypeError, "issubclass() arg 2 must be a class, a tuple of classes, or a union");
	return BOOL(is_subtype(AS(Type, a[0]), AS(Type, a[1])));
}

static Str *attr_name(Val v)
{
	if (!IS(v, K_STR))
		raise(&e_TypeError, "attribute name must be string, not '%s'", type_name(v));
	return intern_str(AS(Str, v));
}
static Val do_getattr(void *p) { Val *a = p; return get_attr(a[0], attr_name(a[1])); }
FN(f_getattr)
{
	Val r;
	if (!NARG(2))
		return do_getattr(a);
	if (protect(do_getattr, a, &r))
		return r;
	if (exc_is(r, &e_AttributeError))
		return a[2];
	throw(r);
}
FN(f_hasattr)
{
	Val r;
	if (protect(do_getattr, a, &r))
		return True;
	if (exc_is(r, &e_AttributeError))
		return False;
	throw(r);
}
FN(f_setattr) { set_attr(a[0], attr_name(a[1]), a[2]); return None; }
FN(f_delattr) { set_attr(a[0], attr_name(a[1]), 0); return None; }

FN(f_callable)
{
	switch (KIND(a[0])) {
	case K_FUNC: case K_BUILTIN: case K_BOUND: case K_TYPE: return True;
	default: return BOOL(find_special(a[0], "__call__"));
	}
}
FN(f_id) { return mk_int((int64_t)a[0]); }
FN(f_hash)
{
	uint64_t h = hash(a[0]);
	return IS(a[0], K_INT) || IS(a[0], K_FLOAT) || IS(a[0], K_BOOL) ? mk_int((int64_t)h) : mk_int((int64_t)(h >> 2));
}

static bool next_sentinel(Iter *it, Val *v)
{
	*v = call0(it->a);
	return !equal(*v, it->b);
}
FN(f_iter)
{
	if (argc == 1)
		return get_iter(a[0]);
	Iter *it = mk_iter(next_sentinel, a[0]);
	it->b = a[1];
	return (Val)it;
}
FN(f_next)
{
	Val v, f;
	Kind k = KIND(a[0]);
	if (k != K_ITER && k != K_GEN && k != K_FILE) { // 用户定义的迭代器: StopIteration原样传出
		f = find_special(a[0], "__next__");
		if (!f)
			raise(&e_TypeError, "'%s' object is not an iterator", type_name(a[0]));
		if (argc == 1)
			return call0(f);
	}
	if (iter_next(a[0], &v))
		return v;
	if (argc > 1)
		return a[1];
	if (k == K_GEN && v != None)
		raise_val(&e_StopIteration, v);
	throw(mk_exc(&e_StopIteration, mk_tuple(0)));
}
FN(f_repr) { return repr_of(a[0]); }
FN(f_ascii)
{
	Str *s = AS(Str, repr_of(a[0]));
	Buf b = {0};
	for (uint32_t i = 0; i < s->len;) {
		int n;
		uint32_t c = utf8_get(s->s + i, &n);
		i += n;
		if (c < 128) {
			buf_putc(&b, (char)c);
			continue;
		}
		int w = c < 256 ? 2 : c < 65536 ? 4 : 8;
		buf_puts(&b, w == 2 ? "\\x" : w == 4 ? "\\u" : "\\U");
		while (w-- > 0)
			buf_putc(&b, "0123456789abcdef"[c >> (4 * w) & 15]);
	}
	return buf_val(&b);
}
FN(f_format) { return format_value(a[0], NARG(1) ? AS(Str, a[1]) : lit("")); }

FN(f_open)
{
	if (!IS(a[0], K_STR))
		raise(&e_TypeError, "expected str, not %s", type_name(a[0]));
	char mode = 'r';
	if (NARG(1)) {
		mode = STR(a[1])[0];
		for (const char *s = STR(a[1]); *s; s++)
			if ((*s != 'r' && *s != 'w' && *s != 'a' && *s != 't') || (s > STR(a[1]) && *s != 't'))
				raise(&e_ValueError, *s == 'b' ? "binary mode is not supported" : "invalid mode: '%S'", a[1]);
	}
	return file_open(STR(a[0]), mode);
}

FN(f_exit)
{
	Val t = mk_tuple(argc);
	if (argc)
		AS(Tuple, t)->a[0] = a[0];
	throw(mk_exc(&e_SystemExit, t));
}

FN(f_dir)
{
	Val r;
	if (argc) {
		r = dir_of(a[0]);
	} else {
		Frame *f = G.frame;
		r = to_list((Val)(f->locals ? f->locals : f->globals));
	}
	list_sort(AS(List, r), 0, false);
	return r;
}
FN(f_globals) { return (Val)G.frame->globals; }
FN(f_locals)
{
	Frame *f = G.frame;
	if (f->locals)
		return (Val)f->locals;
	if (seq(f->code->name->s, "<module>"))
		return (Val)f->globals;
	Val d = mk_dict();
	for (uint32_t i = 0; i < f->code->nfast; i++)
		if (f->code->fast[i] && f->fast[i])
			dict_set(AS(Dict, d), (Val)f->code->fast[i], f->fast[i]);
	for (uint32_t i = 0; i < f->code->ncell + f->code->nfree; i++)
		if (AS(Cell, f->cells[i])->v)
			dict_set(AS(Dict, d), (Val)f->code->cellname[i], AS(Cell, f->cells[i])->v);
	return d;
}
FN(f_vars)
{
	if (argc == 0)
		return f_locals(0, a, NULL);
	if (IS(a[0], K_MODULE))
		return (Val)AS(Obj, a[0])->dict;
	return get_attr(a[0], lit("__dict__"));
}

static Val run_source(int argc, Val *a, int mode)
{
	if (!IS(a[0], K_STR))
		raise(&e_TypeError, "%s() arg 1 must be a string, bytes or code object", mode == 'e' ? "eval" : "exec");
	Dict *g = NARG(1) && a[1] != None ? AS(Dict, a[1]) : G.frame->globals;
	Dict *l = NARG(2) && a[2] != None ? AS(Dict, a[2]) : NARG(1) ? NULL : AS(Dict, f_locals(0, a, NULL));
	Str *s = AS(Str, a[0]);
	uint32_t i = 0;
	while (mode == 'e' && i < s->len && (s->s[i] == ' ' || s->s[i] == '\t'))
		i++;
	Str *file = lit("<string>");
	Code *c = compile(parse(s->s + i, s->len - i, file, false), file, mode);
	return run_code(c, g, l == g ? NULL : l);
}
FN(f_eval) { return run_source(argc, a, 'e'); }
FN(f_exec) { run_source(argc, a, 'x'); return None; }
FN(f_import) { return import_module(intern_str(AS(Str, a[0]))); }

static const BDef funcs[] = {
	{"print", f_print, 0, -1, 0}, {"input", f_input, 0, 1, 0}, {"len", f_len, 1, 1, 0}, {"abs", f_abs, 1, 1, 0}, {"min", f_min, 0, -1, 0},
	{"max", f_max, 0, -1, 0}, {"sum", f_sum, 1, 2, "iterable,start"}, {"sorted", f_sorted, 1, 3, "iterable,key,reverse"},
	{"reversed", f_reversed, 1, 1, 0}, {"enumerate", f_enumerate, 1, 2, "iterable,start"}, {"zip", f_zip, 0, -1, 0}, {"map", f_map, 2, -1, 0},
	{"filter", f_filter, 2, 2, 0}, {"any", f_any, 1, 1, 0}, {"all", f_all, 1, 1, 0}, {"chr", f_chr, 1, 1, 0}, {"ord", f_ord, 1, 1, 0},
	{"hex", f_hex, 1, 1, 0}, {"oct", f_oct, 1, 1, 0}, {"bin", f_bin, 1, 1, 0}, {"round", f_round, 1, 2, "number,ndigits"},
	{"pow", f_power, 2, 3, "base,exp,mod"}, {"divmod", f_divmod, 2, 2, 0}, {"isinstance", f_isinstance, 2, 2, 0}, {"issubclass", f_issubclass, 2, 2, 0},
	{"getattr", f_getattr, 2, 3, 0}, {"hasattr", f_hasattr, 2, 2, 0}, {"setattr", f_setattr, 3, 3, 0}, {"delattr", f_delattr, 2, 2, 0},
	{"callable", f_callable, 1, 1, 0}, {"id", f_id, 1, 1, 0}, {"hash", f_hash, 1, 1, 0}, {"iter", f_iter, 1, 2, 0}, {"next", f_next, 1, 2, 0},
	{"repr", f_repr, 1, 1, 0}, {"ascii", f_ascii, 1, 1, 0}, {"format", f_format, 1, 2, 0}, {"open", f_open, 1, 3, "file,mode,encoding"},
	{"exit", f_exit, 0, 1, 0}, {"quit", f_exit, 0, 1, 0}, {"dir", f_dir, 0, 1, 0}, {"globals", f_globals, 0, 0, 0},
	{"locals", f_locals, 0, 0, 0}, {"vars", f_vars, 0, 1, 0}, {"eval", f_eval, 1, 3, 0}, {"exec", f_exec, 1, 3, 0},
	{"__import__", f_import, 1, 1, 0}, {0},
};

/* ---------------- math ---------------- */

static double num(Val v) { return float_of(v, "must be real number, not %s"); }
static Val result(double r, double x) // 有限的输入得到无穷: 溢出; 得到nan: 超出定义域
{
	if (is_nan(r) && !is_nan(x))
		raise(&e_ValueError, "math domain error");
	if (is_inf(r) && !is_inf(x))
		raise(&e_OverflowError, "math range error");
	return mk_float(r);
}

#define M1(n) FN(m_##n) { double x = num(a[0]); return result(f_##n(x), x); }
M1(exp) M1(sin) M1(cos) M1(tan) M1(asin) M1(acos) M1(atan) M1(sinh) M1(cosh) M1(tanh) M1(asinh) M1(acosh) M1(expm1) M1(fabs)
FN(m_sqrt)
{
	double x = num(a[0]);
	if (x < 0)
		raise(&e_ValueError, "math domain error");
	return mk_float(f_sqrt(x));
}
FN(m_atanh)
{
	double x = num(a[0]);
	if (x <= -1 || x >= 1)
		raise(&e_ValueError, "math domain error");
	return mk_float(f_atanh(x));
}
FN(m_log1p)
{
	double x = num(a[0]);
	if (x <= -1)
		raise(&e_ValueError, "math domain error");
	return mk_float(f_log1p(x));
}

static double log_of(Val v, double (*f)(double)) // 大整数超出double的范围时也能求对数
{
	if (IS(v, K_INT) && int_sign(v) > 0 && int_bitlen(v) > 1000) {
		int64_t e = int_bitlen(v) - 64;
		return f(int_double(int_shift(v, mk_int(e), false))) + (double)e * f(2);
	}
	double x = num(v);
	if (x <= 0)
		raise(&e_ValueError, "math domain error");
	return f(x);
}
FN(m_log)
{
	double x = log_of(a[0], f_log);
	if (NARG(1)) {
		double b = log_of(a[1], f_log);
		if (b == 0)
			raise(&e_ZeroDivisionError, "float division by zero");
		return mk_float(x / b);
	}
	return mk_float(x);
}
FN(m_log2) { return mk_float(log_of(a[0], f_log2)); }
FN(m_log10) { return mk_float(log_of(a[0], f_log10)); }
FN(m_pow)
{
	double x = num(a[0]), y = num(a[1]), r;
	if (x == 0 && y < 0)
		raise(&e_ValueError, "math domain error");
	r = f_pow(x, y);
	return is_inf(x) || is_inf(y) || is_nan(x) ? mk_float(r) : result(r, 0);
}
FN(m_atan2) { return mk_float(f_atan2(num(a[0]), num(a[1]))); }
FN(m_fmod)
{
	double x = num(a[0]), y = num(a[1]);
	if (y == 0 || is_inf(x))
		raise(&e_ValueError, "math domain error");
	return mk_float(f_fmod(x, y));
}
static Val to_whole(Val v, const char *special, double (*f)(double))
{
	Val m = find_special(v, special);
	if (m)
		return call0(m);
	if (IS(v, K_INT) || IS(v, K_BOOL))
		return int_add(v, SM(0));
	return int_from_double(f(num(v)));
}
FN(m_floor) { return to_whole(a[0], "__floor__", f_floor); }
FN(m_ceil) { return to_whole(a[0], "__ceil__", f_ceil); }
FN(m_trunc) { return to_whole(a[0], "__trunc__", f_trunc); }
FN(m_hypot)
{
	double m = 0, s = 0;
	bool inf = false;
	for (int i = 0; i < argc; i++) {
		double x = f_fabs(num(a[i]));
		inf |= is_inf(x);
		m = x > m || is_nan(x) ? x : m;
	}
	if (m == 0 || inf || is_nan(m))
		return mk_float(inf ? 1e308 * 10 : m);
	int e;
	f_frexp(m, &e);
	for (int i = 0; i < argc; i++) { // 缩放到1附近, 平方时不会溢出
		double x = f_ldexp(num(a[i]), -e);
		s += x * x;
	}
	return mk_float(f_ldexp(f_sqrt(s), e));
}
#define PI 3.141592653589793
FN(m_degrees) { return mk_float(num(a[0]) * (180.0 / PI)); }
FN(m_radians) { return mk_float(num(a[0]) * (PI / 180.0)); }
FN(m_copysign) { return mk_float(dfrom((dbits(num(a[0])) & ~(1ull << 63)) | (dbits(num(a[1])) & 1ull << 63))); }
FN(m_isnan) { return BOOL(is_nan(num(a[0]))); }
FN(m_isinf) { return BOOL(is_inf(num(a[0]))); }
FN(m_isfinite) { double x = num(a[0]); return BOOL(!is_nan(x) && !is_inf(x)); }
FN(m_isclose)
{
	double x = num(a[0]), y = num(a[1]), rel = NARG(2) ? num(a[2]) : 1e-9, abs = NARG(3) ? num(a[3]) : 0;
	if (x == y)
		return True;
	if (is_inf(x) || is_inf(y))
		return False;
	double d = f_fabs(x - y);
	return BOOL(d <= f_fabs(rel * y) || d <= f_fabs(rel * x) || d <= abs);
}
FN(m_modf)
{
	double x = num(a[0]), t = f_trunc(x), fr = is_inf(x) ? 0 : x - t;
	if (dbits(x) >> 63)
		fr = -f_fabs(fr);
	return mk_tuple2(mk_float(fr), mk_float(t));
}
FN(m_frexp)
{
	int e = 0;
	double m = f_frexp(num(a[0]), &e);
	return mk_tuple2(mk_float(m), SM(e));
}
FN(m_ldexp)
{
	double x = num(a[0]);
	int64_t e = int_val(a[1], "exponent");
	return result(f_ldexp(x, e > 5000 ? 5000 : e < -5000 ? -5000 : (int)e), x);
}

static Val gcd(Val x, Val y)
{
	Val q, r;
	while (y != SM(0)) {
		int_divmod(x, y, &q, &r);
		x = y, y = r;
	}
	return int_sign(x) < 0 ? int_neg(x) : x;
}
FN(m_gcd)
{
	Val g = SM(0);
	for (int i = 0; i < argc; i++)
		g = gcd(g, index_of(a[i]));
	return g;
}
FN(m_lcm)
{
	Val l = SM(1), q, r;
	for (int i = 0; i < argc; i++) {
		Val x = index_of(a[i]);
		if (x == SM(0))
			return x;
		int_divmod(x, gcd(l, x), &q, &r);
		l = int_mul(l, q);
	}
	return int_sign(l) < 0 ? int_neg(l) : l;
}
static Val product(int64_t lo, int64_t hi) // lo * ... * hi, 对半分使两边长度接近
{
	if (lo > hi)
		return SM(1);
	if (hi - lo < 8) {
		Val r = mk_int(lo);
		while (++lo <= hi)
			r = int_mul(r, mk_int(lo));
		return r;
	}
	int64_t m = lo + (hi - lo) / 2;
	return int_mul(product(lo, m), product(m + 1, hi));
}
FN(m_factorial)
{
	if (IS(a[0], K_FLOAT))
		raise(&e_TypeError, "'float' object cannot be interpreted as an integer");
	int64_t n = int_val(a[0], "factorial() argument");
	if (n < 0)
		raise(&e_ValueError, "factorial() not defined for negative values");
	return product(2, n);
}
FN(m_comb)
{
	int64_t n = int_val(a[0], "n"), k = int_val(a[1], "k");
	if (n < 0 || k < 0)
		raise(&e_ValueError, "%s must be a non-negative integer", n < 0 ? "n" : "k");
	if (k > n)
		return SM(0);
	if (k > n - k)
		k = n - k;
	Val q, r;
	int_divmod(product(n - k + 1, n), product(2, k), &q, &r);
	return q;
}
FN(m_perm)
{
	int64_t n = int_val(a[0], "n"), k = NARG(1) && a[1] != None ? int_val(a[1], "k") : n;
	if (n < 0 || k < 0)
		raise(&e_ValueError, "%s must be a non-negative integer", n < 0 ? "n" : "k");
	return k > n ? SM(0) : product(n - k + 1, n);
}
FN(m_isqrt)
{
	Val n = index_of(a[0]), q, r;
	if (int_sign(n) < 0)
		raise(&e_ValueError, "isqrt() argument must be nonnegative");
	if (n == SM(0))
		return n;
	Val x = int_shift(SM(1), SM((int_bitlen(n) + 1) / 2), true); // 牛顿迭代, 从上方逼近
	for (;;) {
		int_divmod(n, x, &q, &r);
		Val y = int_shift(int_add(x, q), SM(1), false);
		if (int_cmp(y, x) >= 0)
			return x;
		x = y;
	}
}
FN(m_prod)
{
	Val it = get_iter(a[0]), x, p = NARG(1) ? a[1] : SM(1);
	while (iter_next(it, &x))
		p = binop(B_MUL, p, x, false);
	return p;
}
FN(m_fsum) // Shewchuk: 把部分和保存为互不重叠的若干个double, 结果只舍入一次
{
	Val it = get_iter(a[0]), v;
	double *p = gc_atomic(64 * sizeof(double));
	int n = 0, cap = 64;
	while (iter_next(it, &v)) {
		double x = num(v);
		int k = 0;
		for (int j = 0; j < n; j++) {
			double y = p[j];
			if (f_fabs(x) < f_fabs(y)) {
				double t = x;
				x = y, y = t;
			}
			double hi = x + y, lo = y - (hi - x);
			if (lo != 0)
				p[k++] = lo;
			x = hi;
		}
		if (k >= cap) {
			double *q = gc_atomic(2 * cap * sizeof(double));
			mcopy(q, p, cap * sizeof(double));
			p = q, cap *= 2;
		}
		p[k] = x;
		n = k + 1;
	}
	if (n == 0)
		return mk_float(0);
	double hi = p[--n], lo = 0;
	while (n > 0) {
		double x = hi, y = p[--n];
		hi = x + y;
		lo = y - (hi - x);
		if (lo != 0)
			break;
	}
	if (n > 0 && ((lo < 0 && p[n - 1] < 0) || (lo > 0 && p[n - 1] > 0))) { // 恰好一半时由更低的部分决定方向
		double y = lo * 2, x = hi + y;
		if (y == x - hi)
			hi = x;
	}
	return mk_float(hi);
}
FN(m_dist)
{
	Val p = to_list(a[0]), q = to_list(a[1]);
	size_t n = AS(List, p)->n;
	if (n != AS(List, q)->n)
		raise(&e_ValueError, "both points must have the same number of dimensions");
	for (size_t i = 0; i < n; i++)
		AS(List, p)->a[i] = mk_float(num(AS(List, p)->a[i]) - num(AS(List, q)->a[i]));
	return m_hypot(n, AS(List, p)->a, NULL);
}

static const BDef math_defs[] = {
	{"sqrt", m_sqrt, 1, 1, 0}, {"exp", m_exp, 1, 1, 0}, {"log", m_log, 1, 2, 0}, {"log2", m_log2, 1, 1, 0}, {"log10", m_log10, 1, 1, 0},
	{"pow", m_pow, 2, 2, 0}, {"sin", m_sin, 1, 1, 0}, {"cos", m_cos, 1, 1, 0}, {"tan", m_tan, 1, 1, 0}, {"asin", m_asin, 1, 1, 0},
	{"acos", m_acos, 1, 1, 0}, {"atan", m_atan, 1, 1, 0}, {"atan2", m_atan2, 2, 2, 0}, {"sinh", m_sinh, 1, 1, 0}, {"cosh", m_cosh, 1, 1, 0},
	{"tanh", m_tanh, 1, 1, 0}, {"asinh", m_asinh, 1, 1, 0}, {"acosh", m_acosh, 1, 1, 0}, {"atanh", m_atanh, 1, 1, 0}, {"expm1", m_expm1, 1, 1, 0},
	{"log1p", m_log1p, 1, 1, 0}, {"fabs", m_fabs, 1, 1, 0}, {"floor", m_floor, 1, 1, 0}, {"ceil", m_ceil, 1, 1, 0}, {"trunc", m_trunc, 1, 1, 0},
	{"fmod", m_fmod, 2, 2, 0}, {"hypot", m_hypot, 0, -1, 0}, {"degrees", m_degrees, 1, 1, 0}, {"radians", m_radians, 1, 1, 0},
	{"copysign", m_copysign, 2, 2, 0}, {"isnan", m_isnan, 1, 1, 0}, {"isinf", m_isinf, 1, 1, 0}, {"isfinite", m_isfinite, 1, 1, 0},
	{"isclose", m_isclose, 2, 4, "a,b,rel_tol,abs_tol"}, {"modf", m_modf, 1, 1, 0}, {"frexp", m_frexp, 1, 1, 0}, {"ldexp", m_ldexp, 2, 2, 0},
	{"gcd", m_gcd, 0, -1, 0}, {"lcm", m_lcm, 0, -1, 0}, {"factorial", m_factorial, 1, 1, 0}, {"comb", m_comb, 2, 2, 0}, {"perm", m_perm, 1, 2, 0},
	{"isqrt", m_isqrt, 1, 1, 0}, {"prod", m_prod, 1, 2, "iterable,start"}, {"fsum", m_fsum, 1, 1, 0}, {"dist", m_dist, 2, 2, 0}, {0},
};

/* ---------------- time、os、sys、gc ---------------- */

FN(t_now) { return mk_float(os_time_us() / 1e6); }
FN(t_now_ns) { return mk_int(os_time_us() * 1000); }
FN(t_sleep)
{
	double s = num(a[0]);
	if (s < 0)
		raise(&e_ValueError, "sleep length must be non-negative");
	out_flush();
	os_sleep_us((uint64_t)(s * 1e6));
	if (take_interrupt())
		raise(&e_KeyboardInterrupt, "");
	return None;
}
static const BDef time_defs[] = {
	{"time", t_now, 0, 0, 0}, {"monotonic", t_now, 0, 0, 0}, {"perf_counter", t_now, 0, 0, 0}, {"process_time", t_now, 0, 0, 0},
	{"time_ns", t_now_ns, 0, 0, 0}, {"perf_counter_ns", t_now_ns, 0, 0, 0}, {"sleep", t_sleep, 1, 1, 0}, {0},
};

static Val dir_list;
static void add_entry(const char *name)
{
	if (!seq(name, ".") && !seq(name, ".."))
		list_push(AS(List, dir_list), mk_str(name));
}
static void __attribute__((noreturn)) no_file(Val path)
{
	Val x[3] = {SM(2), mk_str("No such file or directory"), path};
	throw(call((Val)&e_FileNotFoundError, 3, x, NULL));
}
FN(os_listdir_)
{
	Val path = argc ? a[0] : mk_str(".");
	dir_list = mk_list(0);
	if (os_listdir(STR(path), add_entry) < 0)
		no_file(path);
	Val r = dir_list;
	dir_list = 0;
	return r;
}
FN(os_remove_)
{
	if (!os_remove(STR(a[0])))
		no_file(a[0]);
	return None;
}
static void ignore(const char *name) {}
FN(os_exists)
{
	int fd = os_open(STR(a[0]), 'r');
	if (fd >= 0)
		os_close(fd);
	return BOOL(fd >= 0 || os_listdir(STR(a[0]), ignore) == 0);
}
FN(os_isdir) { return BOOL(os_listdir(STR(a[0]), ignore) == 0); }
FN(os_isfile) { return BOOL(os_exists(1, a, NULL) == True && os_isdir(1, a, NULL) == False); }
static const BDef os_defs[] = {{"listdir", os_listdir_, 0, 1, 0}, {"remove", os_remove_, 1, 1, 0}, {"unlink", os_remove_, 1, 1, 0},
	{"_exists", os_exists, 1, 1, 0}, {"_isdir", os_isdir, 1, 1, 0}, {"_isfile", os_isfile, 1, 1, 0}, {0}};

FN(s_getlimit) { return SM(G.limit); }
FN(s_setlimit)
{
	int64_t n = int_val(a[0], "recursion limit");
	if (n < 1)
		raise(&e_ValueError, "recursion limit must be greater or equal than 1");
	G.limit = n > 1000000 ? 1000000 : (int)n;
	return None;
}
FN(s_exc_info)
{
	Val h = 0;
	for (Frame *f = G.frame; f && !h; f = f->back)
		h = f->handled;
	Tuple *t = AS(Tuple, mk_tuple(3));
	t->a[0] = h ? (Val)TYPE(h) : None, t->a[1] = h ? h : None, t->a[2] = None;
	return (Val)t;
}
FN(s_intern) { return (Val)intern_str(AS(Str, a[0])); }
static const BDef sys_defs[] = {
	{"exit", f_exit, 0, 1, 0}, {"getrecursionlimit", s_getlimit, 0, 0, 0}, {"setrecursionlimit", s_setlimit, 1, 1, 0},
	{"exc_info", s_exc_info, 0, 0, 0}, {"intern", s_intern, 1, 1, 0}, {0},
};

FN(g_collect)
{
	gc_collect();
	return SM(0);
}
FN(g_live) { return mk_int(gc_live()); }
FN(g_count) { return mk_int(gc_count); }
static const BDef gc_defs[] = {{"collect", g_collect, 0, 0, 0}, {"live_bytes", g_live, 0, 0, 0}, {"count", g_count, 0, 0, 0}, {0}};

/* ---------------- _random: MT19937 ---------------- */

#define MT_N 624
typedef struct MT { uint32_t s[MT_N]; int i; } MT; // 放在一个str对象的内容里

static MT *mt_of(Val v)
{
	if (!IS(v, K_STR) || AS(Str, v)->len != sizeof(MT) + 8)
		raise(&e_TypeError, "bad random state");
	return (MT *)(((uintptr_t)STR(v) + 7) & ~7ul);
}

static uint32_t mt_next(MT *m)
{
	if (m->i >= MT_N) {
		for (int k = 0; k < MT_N; k++) {
			uint32_t y = (m->s[k] & 0x80000000u) | (m->s[(k + 1) % MT_N] & 0x7fffffffu);
			m->s[k] = m->s[(k + 397) % MT_N] ^ y >> 1 ^ (y & 1 ? 0x9908b0dfu : 0);
		}
		m->i = 0;
	}
	uint32_t y = m->s[m->i++];
	y ^= y >> 11;
	y ^= y << 7 & 0x9d2c5680u;
	y ^= y << 15 & 0xefc60000u;
	return y ^ y >> 18;
}

FN(r_new)
{
	Str *s = str_alloc(sizeof(MT) + 8);
	mzero(s->s, s->len);
	s->nch = s->len;
	mt_of((Val)s)->i = MT_N;
	return (Val)s;
}
FN(r_seed)
{
	MT *m = mt_of(a[0]);
	Val v = index_of(a[1]), mask = SM(0xffffffff);
	if (int_sign(v) < 0)
		v = int_neg(v);
	int n = (int)((int_bitlen(v) + 31) / 32);
	if (n == 0)
		n = 1;
	uint32_t *key = gc_atomic(n * 4), *s = m->s;
	for (int i = 0; i < n; i++)
		key[i] = (uint32_t)SMV(int_bits('&', int_shift(v, SM(32 * i), false), mask));
	s[0] = 19650218u;
	for (uint32_t i = 1; i < MT_N; i++)
		s[i] = 1812433253u * (s[i - 1] ^ s[i - 1] >> 30) + i;
	int i = 1, j = 0;
	for (int k = MT_N > n ? MT_N : n; k; k--) {
		s[i] = (s[i] ^ (s[i - 1] ^ s[i - 1] >> 30) * 1664525u) + key[j] + (uint32_t)j;
		if (++i >= MT_N)
			s[0] = s[MT_N - 1], i = 1;
		if (++j >= n)
			j = 0;
	}
	for (int k = MT_N - 1; k; k--) {
		s[i] = (s[i] ^ (s[i - 1] ^ s[i - 1] >> 30) * 1566083941u) - (uint32_t)i;
		if (++i >= MT_N)
			s[0] = s[MT_N - 1], i = 1;
	}
	s[0] = 0x80000000u;
	m->i = MT_N;
	return None;
}
FN(r_random)
{
	MT *m = mt_of(a[0]);
	uint32_t x = mt_next(m) >> 5, y = mt_next(m) >> 6;
	return mk_float((x * 67108864.0 + y) * (1.0 / 9007199254740992.0));
}
FN(r_bits)
{
	MT *m = mt_of(a[0]);
	int64_t k = int_val(a[1], "number of bits");
	if (k < 0)
		raise(&e_ValueError, "number of bits must be non-negative");
	Val r = SM(0);
	for (int64_t i = 0; k > 0; i += 32, k -= 32) {
		uint32_t x = mt_next(m);
		if (k < 32)
			x >>= 32 - k;
		r = int_bits('|', r, int_shift(SM(x), SM(i), true));
	}
	return r;
}
static const BDef random_defs[] = {{"new", r_new, 0, 0, 0}, {"seed", r_seed, 2, 2, 0}, {"random", r_random, 1, 1, 0}, {"getrandbits", r_bits, 2, 2, 0}, {0}};

/* ---------------- 模块的创建 ---------------- */

static void add_funcs(Dict *d, const BDef *f)
{
	for (; f->name; f++)
		dset(d, f->name, mk_builtin(f));
}

Val builtin_module(Str *name)
{
	const char *n = name->s;
	const BDef *defs = seq(n, "math") ? math_defs : seq(n, "time") ? time_defs : seq(n, "_os") ? os_defs : seq(n, "sys") ? sys_defs :
		seq(n, "gc") ? gc_defs : seq(n, "_random") ? random_defs : NULL;
	bool builtins = seq(n, "builtins");
	if (!defs && !builtins)
		return 0;
	Module *m = new_obj(&t_module, sizeof(Module));
	m->name = name;
	Dict *d = m->o.dict = builtins ? G.builtins : AS(Dict, mk_dict());
	if (builtins)
		return (Val)m;
	dset(d, "__name__", (Val)name);
	add_funcs(d, defs);
	if (seq(n, "math")) {
		dset(d, "pi", mk_float(PI));
		dset(d, "e", mk_float(2.718281828459045));
		dset(d, "tau", mk_float(2 * PI));
		dset(d, "inf", mk_float(1e308 * 10));
		dset(d, "nan", mk_float(dfrom(0x7ff8000000000000ull)));
	} else if (seq(n, "sys")) {
		Tuple *v = AS(Tuple, mk_tuple(5));
		v->a[0] = SM(3), v->a[1] = SM(10), v->a[2] = SM(0), v->a[3] = mk_str("final"), v->a[4] = SM(0);
		dset(d, "argv", G.argv);
		dset(d, "path", G.path);
		dset(d, "modules", (Val)G.modules);
		dset(d, "maxsize", mk_int(INT64_MAX));
		dset(d, "version_info", (Val)v);
		dset(d, "version", mk_str("3.10 (Astra)"));
#ifdef PY_HOST
		dset(d, "platform", mk_str("linux"));
#else
		dset(d, "platform", mk_str("astra"));
#endif
		dset(d, "stdin", file_new(0, 'r', "<stdin>"));
		dset(d, "stdout", file_new(1, 'w', "<stdout>"));
		dset(d, "stderr", file_new(2, 'w', "<stderr>"));
	}
	return (Val)m;
}

void func_init(void)
{
	gc_root(&dir_list, sizeof(dir_list));
	add_funcs(G.builtins, funcs);
	static Type *const types[] = {&t_object, &t_type, &t_int, &t_float, &t_bool, &t_str, &t_list, &t_tuple, &t_dict, &t_set, &t_frozenset,
		&t_range, &t_slice, &t_property, &t_static, &t_classm, &t_super};
	for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++)
		dict_set(G.builtins, (Val)intern_str(types[i]->name), (Val)types[i]);
#define X(n, b) dset(G.builtins, #n, (Val)&e_##n);
	EXC_LIST(X)
#undef X
	dset(G.builtins, "IOError", (Val)&e_OSError);
	dset(G.builtins, "NotImplemented", NotImpl);
	dset(G.builtins, "Ellipsis", (Val)&ellipsis_obj);
	dset(G.builtins, "__name__", mk_str("builtins"));
}
