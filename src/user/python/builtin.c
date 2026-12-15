/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	内置类型的构造函数与方法
	每个函数的参数是 (参数个数, 参数数组, 关键字参数); 方法的a[0]是self, __new__的a[0]是类
*/
#include "py.h"

#define FN(name) static Val name(int argc, Val *a, Dict *kw)
#define SELF(T) AS(T, a[0])

/* ---------------- 公共的特殊方法 ---------------- */

FN(o_new)
{
	Type *t = AS(Type, a[0]);
	if (!IS(a[0], K_TYPE))
		raise(&e_TypeError, "object.__new__(X): X is not a type object (%s)", type_name(a[0]));
	if (t->kind == K_OBJECT)
		return (Val)new_obj(t, sizeof(Obj));
	if (!t->user)
		raise(&e_TypeError, "cannot create '%s' instances", t->name->s);
	raise(&e_TypeError, "object.__new__(%s) is not safe, use %s.__new__()", t->name->s, AS(Type, AS(Tuple, t->bases)->a[0])->name->s);
}

FN(o_init)
{
	if (argc > 1 || kw) { // 没有定义__init__的类不接受参数 (定义了__new__时由它检查)
		Val n = type_lookup(TYPE(a[0]), lit("__new__")), i = type_lookup(TYPE(a[0]), lit("__init__"));
		if (KIND(a[0]) == K_OBJECT && IS(n, K_BUILTIN))
			raise(&e_TypeError, IS(i, K_BUILTIN) ? "%s() takes no arguments" :
				"object.__init__() takes exactly one argument (the instance to initialize)", type_name(a[0]));
	}
	return None;
}

FN(o_repr) { return default_repr(a[0]); }
FN(o_str) { return IS(a[0], K_STR) ? mk_strn(STR(a[0]), SELF(Str)->len) : IS(a[0], K_EXC) ? str_exc(a[0]) : repr_of(a[0]); }
FN(o_eq) { return equal_native(a[0], a[1]) ? True : KIND(a[0]) == K_OBJECT ? NotImpl : False; }
FN(o_ne)
{
	Val f = find_special(a[0], "__eq__"), r = f ? call1(f, a[1]) : BOOL(equal_native(a[0], a[1]));
	return r == NotImpl ? r : BOOL(!is_true(r));
}
FN(o_hash) { return int_bits('&', mk_int((int64_t)(hash_native(a[0]) >> 2)), SM(SM_MAX)); }
FN(o_getattr) { return get_attr(a[0], AS(Str, a[1])); }
FN(o_setattr)
{
	/* 用户的__setattr__里调用object.__setattr__: 直接写入, 不再经过用户的方法 */
	Type *t = TYPE(a[0]);
	Val p = type_lookup(t, AS(Str, a[1]));
	if (t->user && t->kind != K_TYPE && !(p && !IS_SM(p) && (KIND(p) == K_PROPERTY || TYPE(p)->user))) {
		Obj *o = SELF(Obj);
		if (!o->dict)
			o->dict = AS(Dict, mk_dict());
		dict_set(o->dict, (Val)intern_str(AS(Str, a[1])), a[2]);
		return None;
	}
	set_attr(a[0], AS(Str, a[1]), a[2]);
	return None;
}
FN(o_delattr)
{
	if (TYPE(a[0])->user && !IS(a[0], K_TYPE)) {
		if (!SELF(Obj)->dict || !dict_del(SELF(Obj)->dict, a[1]))
			raise(&e_AttributeError, "%S", a[1]);
	} else {
		set_attr(a[0], AS(Str, a[1]), 0);
	}
	return None;
}
FN(o_format) { return format_value(str_of(a[0]), AS(Str, a[1])); }
FN(o_dir) { return dir_of(a[0]); }
FN(o_init_subclass) { return None; }

static const BDef object_defs[] = {
	{"__new__", o_new, 1, -1, 0}, {"__init__", o_init, 1, -1, 0}, {"__repr__", o_repr, 1, 1, 0}, {"__str__", o_str, 1, 1, 0},
	{"__eq__", o_eq, 2, 2, 0}, {"__ne__", o_ne, 2, 2, 0}, {"__hash__", o_hash, 1, 1, 0}, {"__getattribute__", o_getattr, 2, 2, 0},
	{"__setattr__", o_setattr, 3, 3, 0}, {"__delattr__", o_delattr, 2, 2, 0}, {"__format__", o_format, 2, 2, 0},
	{"__dir__", o_dir, 1, 1, 0}, {"__init_subclass__", o_init_subclass, 0, -1, 0}, {0},
};

/* 容器共用 */
FN(c_len) { return mk_int(length_native(a[0])); }
FN(c_iter) { return get_iter_native(a[0]); }
FN(c_contains) { return BOOL(contains_native(a[0], a[1])); }
FN(c_getitem) { return get_item_native(a[0], a[1]); }
FN(c_setitem) { set_item_native(a[0], a[1], a[2]); return None; }
FN(c_delitem) { set_item_native(a[0], a[1], 0); return None; }
FN(c_next)
{
	Val v;
	if (iter_next(a[0], &v))
		return v;
	if (v != None && IS(a[0], K_GEN)) // 生成器的返回值
		raise_val(&e_StopIteration, v);
	raise(&e_StopIteration, "");
}
FN(c_lt) { return compare(C_LT, a[0], a[1]); }
FN(c_le) { return compare(C_LE, a[0], a[1]); }
FN(c_gt) { return compare(C_GT, a[0], a[1]); }
FN(c_ge) { return compare(C_GE, a[0], a[1]); }

#define BIN(name, op) FN(name) { return binop_native(op, a[0], a[1], false); } FN(r##name) { return binop_native(op, a[1], a[0], false); }
BIN(b_add, B_ADD) BIN(b_sub, B_SUB) BIN(b_mul, B_MUL) BIN(b_div, B_DIV) BIN(b_floor, B_FLOOR) BIN(b_mod, B_MOD) BIN(b_pow, B_POW)
BIN(b_lsh, B_LSH) BIN(b_rsh, B_RSH) BIN(b_and, B_AND) BIN(b_or, B_OR) BIN(b_xor, B_XOR)
FN(n_neg) { return neg(a[0]); }
FN(n_abs)
{
	if (IS(a[0], K_FLOAT))
		return mk_float(f_fabs(SELF(Float)->v));
	return int_sign(a[0]) < 0 ? int_neg(a[0]) : int_add(a[0], SM(0));
}
FN(n_bool) { return BOOL(IS(a[0], K_FLOAT) ? SELF(Float)->v != 0 : int_sign(a[0]) != 0); }
FN(n_int) { return IS(a[0], K_FLOAT) ? int_from_double(SELF(Float)->v) : int_add(a[0], SM(0)); }
FN(n_float) { return IS(a[0], K_FLOAT) ? mk_float(SELF(Float)->v) : mk_float(int_double(a[0])); }

#define CMPS {"__lt__", c_lt, 2, 2, 0}, {"__le__", c_le, 2, 2, 0}, {"__gt__", c_gt, 2, 2, 0}, {"__ge__", c_ge, 2, 2, 0}
#define SIZED {"__len__", c_len, 1, 1, 0}, {"__iter__", c_iter, 1, 1, 0}, {"__contains__", c_contains, 2, 2, 0}
#define ARITH {"__add__", b_add, 2, 2, 0}, {"__radd__", rb_add, 2, 2, 0}, {"__sub__", b_sub, 2, 2, 0}, {"__rsub__", rb_sub, 2, 2, 0}, \
	{"__mul__", b_mul, 2, 2, 0}, {"__rmul__", rb_mul, 2, 2, 0}, {"__truediv__", b_div, 2, 2, 0}, {"__rtruediv__", rb_div, 2, 2, 0}, \
	{"__floordiv__", b_floor, 2, 2, 0}, {"__rfloordiv__", rb_floor, 2, 2, 0}, {"__mod__", b_mod, 2, 2, 0}, {"__rmod__", rb_mod, 2, 2, 0}, \
	{"__pow__", b_pow, 2, 2, 0}, {"__rpow__", rb_pow, 2, 2, 0}, {"__neg__", n_neg, 1, 1, 0}, {"__abs__", n_abs, 1, 1, 0}, \
	{"__bool__", n_bool, 1, 1, 0}, {"__int__", n_int, 1, 1, 0}, {"__float__", n_float, 1, 1, 0}

/* ---------------- int、float、bool ---------------- */

/* 子类的实例: 复制一份, 换成子类的类型 (小整数也要变成真正的对象) */
static Val as_subclass(Val v, Type *t, Type *base)
{
	if (t == base)
		return v;
	if (base == &t_int) {
		int64_t i;
		bool small = IS_SM(v);
		uint32_t n = small ? 2 : AS(Int, v)->n;
		Int *o = gc_alloc(sizeof(Int) + n * 4);
		o->o.type = t;
		if (small) {
			i = SMV(v);
			uint64_t u = i < 0 ? -(uint64_t)i : (uint64_t)i;
			o->neg = i < 0, o->d[0] = (uint32_t)u, o->d[1] = (uint32_t)(u >> 32);
			o->n = o->d[1] ? 2 : o->d[0] ? 1 : 0;
		} else {
			o->neg = AS(Int, v)->neg, o->n = n;
			mcopy(o->d, AS(Int, v)->d, n * 4);
		}
		return (Val)o;
	}
	if (base == &t_float) {
		Float *f = new_obj(t, sizeof(Float));
		f->v = AS(Float, v)->v;
		return (Val)f;
	}
	if (base == &t_str) {
		Str *s = AS(Str, v), *r = gc_alloc(sizeof(Str) + s->len + 1);
		r->o.type = t;
		r->len = s->len, r->nch = s->nch;
		mcopy(r->s, s->s, s->len);
		return (Val)r;
	}
	Tuple *s = AS(Tuple, v), *r = new_obj(t, sizeof(Tuple) + s->n * sizeof(Val));
	r->n = s->n;
	mcopy(r->a, s->a, s->n * sizeof(Val));
	return (Val)r;
}

static Val to_int(int argc, Val *a)
{
	if (argc < 2)
		return SM(0);
	Val v = a[1], f;
	if (NARG(2)) {
		int64_t base = int_val(a[2], "base");
		if (!IS(v, K_STR))
			raise(&e_TypeError, "int() can't convert non-string with explicit base");
		if (base != 0 && (base < 2 || base > 36))
			raise(&e_ValueError, "int() base must be >= 2 and <= 36, or 0");
		bool ok;
		Val r = int_parse(STR(v), AS(Str, v)->len, (int)base, &ok);
		if (!ok)
			raise(&e_ValueError, "invalid literal for int() with base %d: %R", (int)base, v);
		return r;
	}
	if (TYPE(v)->user && ((f = find_special(v, "__int__")) || (f = find_special(v, "__index__")) || (f = find_special(v, "__trunc__"))))
		return call0(f);
	if (IS(v, K_INT) || IS(v, K_BOOL))
		return int_add(v, SM(0));
	if (IS(v, K_FLOAT))
		return int_from_double(AS(Float, v)->v);
	if (IS(v, K_STR)) {
		bool ok;
		Val r = int_parse(STR(v), AS(Str, v)->len, 10, &ok);
		if (!ok)
			raise(&e_ValueError, "invalid literal for int() with base 10: %R", v);
		return r;
	}
	raise(&e_TypeError, "int() argument must be a string, a bytes-like object or a real number, not '%s'", type_name(v));
}
FN(int_new) { return as_subclass(to_int(argc, a), AS(Type, a[0]), &t_int); }

double float_of(Val v, const char *what) // math模块也使用
{
	Val f;
	if (IS(v, K_FLOAT))
		return AS(Float, v)->v;
	if (IS(v, K_INT) || IS(v, K_BOOL))
		return int_double(v);
	if ((f = find_special(v, "__float__")) || (f = find_special(v, "__index__")))
		return float_of(call0(f), what);
	raise(&e_TypeError, what, type_name(v));
}

FN(float_new)
{
	double d = 0;
	if (argc > 1) {
		if (IS(a[1], K_STR)) {
			bool ok;
			d = float_parse(STR(a[1]), AS(Str, a[1])->len, &ok);
			if (!ok)
				raise(&e_ValueError, "could not convert string to float: %R", a[1]);
		} else {
			d = float_of(a[1], "float() argument must be a string or a real number, not '%s'");
		}
	}
	return as_subclass(mk_float(d), AS(Type, a[0]), &t_float);
}

FN(bool_new) { return BOOL(argc > 1 && is_true(a[1])); }
FN(int_bit_length) { return mk_int(int_bitlen(a[0])); }
FN(int_bit_count)
{
	int64_t n = 0;
	Str *s = AS(Str, int_str(int_sign(a[0]) < 0 ? int_neg(a[0]) : a[0], 2));
	for (uint32_t i = 0; i < s->len; i++)
		n += s->s[i] == '1';
	return SM(n);
}
FN(int_conj) { return a[0]; }
FN(int_ratio) { return mk_tuple2(a[0], SM(1)); }
FN(float_is_integer) { double d = SELF(Float)->v; return BOOL(!is_inf(d) && f_floor(d) == d); }
FN(float_ratio)
{
	double d = SELF(Float)->v;
	if (is_inf(d) || is_nan(d))
		raise(is_inf(d) ? &e_OverflowError : &e_ValueError, "cannot convert %s to integer ratio", is_inf(d) ? "Infinity" : "NaN");
	int e;
	double m = f_frexp(d, &e);
	for (int i = 0; i < 60 && f_floor(m) != m; i++)
		m *= 2, e--;
	Val n = int_from_double(m), q = SM(1);
	if (e > 0)
		n = int_shift(n, SM(e), true);
	else
		q = int_shift(q, SM(-e), true);
	return mk_tuple2(n, q);
}

static const BDef int_defs[] = {
	{"__new__", int_new, 1, 3, "cls,x,base"}, {"bit_length", int_bit_length, 1, 1, 0}, {"bit_count", int_bit_count, 1, 1, 0},
	{"conjugate", int_conj, 1, 1, 0}, {"as_integer_ratio", int_ratio, 1, 1, 0}, ARITH, CMPS,
	{"__lshift__", b_lsh, 2, 2, 0}, {"__rshift__", b_rsh, 2, 2, 0}, {"__and__", b_and, 2, 2, 0}, {"__or__", b_or, 2, 2, 0},
	{"__xor__", b_xor, 2, 2, 0}, {"__rlshift__", rb_lsh, 2, 2, 0}, {"__rrshift__", rb_rsh, 2, 2, 0}, {"__rand__", rb_and, 2, 2, 0},
	{"__ror__", rb_or, 2, 2, 0}, {"__rxor__", rb_xor, 2, 2, 0}, {"__index__", n_int, 1, 1, 0}, {0},
};
static const BDef float_defs[] = {
	{"__new__", float_new, 1, 2, 0}, {"is_integer", float_is_integer, 1, 1, 0}, {"as_integer_ratio", float_ratio, 1, 1, 0},
	ARITH, CMPS, {0},
};
static const BDef bool_defs[] = {{"__new__", bool_new, 1, 2, 0}, {0}};

/* ---------------- str ---------------- */

static bool is_space(char c) { return c == ' ' || (c >= 9 && c <= 13) || (c >= 28 && c <= 31); }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_letter(char c) { return is_upper(c) || is_lower(c) || (c & 0x80); } // 非ASCII字符都当作字母
static bool is_num(char c) { return c >= '0' && c <= '9'; }

static Str *need_str(Val v, const char *fn)
{
	if (!IS(v, K_STR))
		raise(&e_TypeError, "%s() argument must be str, not %s", fn, type_name(v));
	return AS(Str, v);
}

FN(str_new) { return as_subclass(argc > 1 ? str_of(a[1]) : mk_strn("", 0), AS(Type, a[0]), &t_str); }

/* 在s的[from,to)字节范围内找t; 没有返回-1 */
static int64_t find_in(const char *s, int64_t from, int64_t to, Str *t, bool last)
{
	int64_t n = t->len;
	if (last) {
		for (int64_t i = to - n; i >= from; i--)
			if (mcmp(s + i, t->s, n) == 0)
				return i;
		return -1;
	}
	char c = t->s[0];
	for (int64_t i = from; i + n <= to; i++)
		if ((n == 0 || s[i] == c) && mcmp(s + i, t->s, n) == 0)
			return i;
	return -1;
}

/* start、end参数 (字符编号) -> 字节范围; 范围无效返回false */
static bool range_args(Str *s, int argc, Val *a, int64_t *from, int64_t *to)
{
	int64_t n = s->nch, b = NARG(2) && a[2] != None ? int_val(a[2], "index") : 0, e = NARG(3) && a[3] != None ? int_val(a[3], "index") : n;
	b = b < 0 ? (b + n < 0 ? 0 : b + n) : b;
	e = e < 0 ? (e + n < 0 ? 0 : e + n) : e > n ? n : e;
	if (b > n)
		return false;
	*from = str_off(s, b), *to = str_off(s, e);
	return b <= e;
}

static int64_t char_index(Str *s, int64_t off)
{
	if (off < 0 || s->nch == s->len)
		return off;
	int64_t n = 0;
	for (int64_t i = 0; i < off; i++)
		n += (s->s[i] & 0xc0) != 0x80;
	return n;
}

static Val do_find(int argc, Val *a, bool last, bool must)
{
	Str *s = SELF(Str), *t = need_str(a[1], "find");
	int64_t from, to, r = range_args(s, argc, a, &from, &to) ? find_in(s->s, from, to, t, last) : -1;
	if (r < 0 && must)
		raise(&e_ValueError, "substring not found");
	return SM(char_index(s, r));
}
FN(str_find) { return do_find(argc, a, false, false); }
FN(str_rfind) { return do_find(argc, a, true, false); }
FN(str_index) { return do_find(argc, a, false, true); }
FN(str_rindex) { return do_find(argc, a, true, true); }

FN(str_count)
{
	Str *s = SELF(Str), *t = need_str(a[1], "count");
	int64_t from, to, n = 0;
	if (!range_args(s, argc, a, &from, &to))
		return SM(0);
	if (t->len == 0)
		return SM(char_index(s, to) - char_index(s, from) + 1);
	while ((from = find_in(s->s, from, to, t, false)) >= 0)
		n++, from += t->len;
	return SM(n);
}

static bool affix(Str *s, int64_t from, int64_t to, Val x, bool end)
{
	if (IS(x, K_TUPLE)) {
		for (size_t i = 0; i < AS(Tuple, x)->n; i++)
			if (affix(s, from, to, AS(Tuple, x)->a[i], end))
				return true;
		return false;
	}
	if (!IS(x, K_STR))
		raise(&e_TypeError, "%s first arg must be str or a tuple of str, not %s", end ? "endswith" : "startswith", type_name(x));
	Str *t = AS(Str, x);
	return to - from >= t->len && mcmp(s->s + (end ? to - t->len : from), t->s, t->len) == 0;
}
static Val do_affix(int argc, Val *a, bool end)
{
	int64_t from, to;
	return BOOL(range_args(SELF(Str), argc, a, &from, &to) && affix(SELF(Str), from, to, a[1], end));
}
FN(str_startswith) { return do_affix(argc, a, false); }
FN(str_endswith) { return do_affix(argc, a, true); }
FN(str_removeprefix)
{
	Str *s = SELF(Str), *t = need_str(a[1], "removeprefix");
	return affix(s, 0, s->len, a[1], false) ? mk_strn(s->s + t->len, s->len - t->len) : mk_strn(s->s, s->len);
}
FN(str_removesuffix)
{
	Str *s = SELF(Str), *t = need_str(a[1], "removesuffix");
	return t->len && affix(s, 0, s->len, a[1], true) ? mk_strn(s->s, s->len - t->len) : mk_strn(s->s, s->len);
}

enum { U_UPPER, U_LOWER, U_SWAP, U_TITLE, U_CAP };
static Val change_case(Str *s, int how)
{
	Str *r = str_alloc(s->len);
	bool start = true;
	for (uint32_t i = 0; i < s->len; i++) {
		char c = s->s[i];
		bool up = how == U_UPPER || (how == U_SWAP && is_lower(c)) || ((how == U_TITLE || how == U_CAP) && start);
		r->s[i] = up && is_lower(c) ? c - 32 : !up && is_upper(c) ? c + 32 : c;
		start = how == U_TITLE ? !is_letter(c) : false;
	}
	return str_done(r);
}
FN(str_upper) { return change_case(SELF(Str), U_UPPER); }
FN(str_lower) { return change_case(SELF(Str), U_LOWER); }
FN(str_swapcase) { return change_case(SELF(Str), U_SWAP); }
FN(str_title) { return change_case(SELF(Str), U_TITLE); }
FN(str_capitalize) { return change_case(SELF(Str), U_CAP); }

static Val all_chars(Str *s, bool (*f)(char))
{
	for (uint32_t i = 0; i < s->len; i++)
		if (!f(s->s[i]))
			return False;
	return BOOL(s->len > 0);
}
static bool is_alnum(char c) { return is_letter(c) || is_num(c); }
static bool is_print(char c) { return (unsigned char)c >= 32 && c != 127; }
FN(str_isspace) { return all_chars(SELF(Str), is_space); }
FN(str_isdigit) { return all_chars(SELF(Str), is_num); }
/* 非ASCII字符没有完整的Unicode分类表, 只排除常见的标点与符号区段, 其余当作字母 */
static bool wide_letter(uint32_t c)
{
	if (c < 0xc0)
		return c == 0xaa || c == 0xb5 || c == 0xba;
	return c != 0xd7 && c != 0xf7 && !(c >= 0x2000 && c < 0x2c00) && !(c >= 0x3000 && c < 0x3041 && c != 0x3005) &&
	       !(c >= 0xfe30 && c < 0xfe70) && !(c >= 0xff00 && c < 0xff21) && !(c >= 0x1f000 && c < 0x20000);
}
static Val letters(Str *s, bool num)
{
	for (const char *p = s->s, *e = p + s->len; p < e;) {
		int n;
		uint32_t c = utf8_get(p, &n);
		if (n == 1 ? !(is_letter(*p) || (num && is_num(*p))) : !wide_letter(c))
			return False;
		p += n;
	}
	return BOOL(s->len > 0);
}
FN(str_isalpha) { return letters(SELF(Str), false); }
FN(str_isalnum) { return letters(SELF(Str), true); }
FN(str_isprintable) { return SELF(Str)->len ? all_chars(SELF(Str), is_print) : True; }
FN(str_isascii)
{
	return BOOL(SELF(Str)->len == SELF(Str)->nch);
}
FN(str_isidentifier)
{
	Str *s = SELF(Str);
	if (!s->len || is_num(s->s[0]))
		return False;
	for (uint32_t i = 0; i < s->len; i++)
		if (!is_alnum(s->s[i]) && s->s[i] != '_')
			return False;
	return True;
}
static Val case_is(Str *s, bool up)
{
	bool any = false;
	for (uint32_t i = 0; i < s->len; i++) {
		if (up ? is_lower(s->s[i]) : is_upper(s->s[i]))
			return False;
		any |= up ? is_upper(s->s[i]) : is_lower(s->s[i]);
	}
	return BOOL(any);
}
FN(str_isupper) { return case_is(SELF(Str), true); }
FN(str_islower) { return case_is(SELF(Str), false); }
FN(str_istitle)
{
	Str *s = SELF(Str);
	bool any = false, prev = false;
	for (uint32_t i = 0; i < s->len; i++) {
		char c = s->s[i];
		if (is_upper(c) ? prev : is_lower(c) && !prev)
			return False;
		prev = is_letter(c);
		any |= prev;
	}
	return BOOL(any);
}

static bool in_set(Str *set, const char *s, int n)
{
	for (uint32_t i = 0; i < set->len;) {
		int k = utf8_len(set->s + i, set->s + set->len);
		if (k == n && mcmp(set->s + i, s, n) == 0)
			return true;
		i += k;
	}
	return false;
}
static Val do_strip(int argc, Val *a, bool left, bool right)
{
	Str *s = SELF(Str), *set = NARG(1) && a[1] != None ? need_str(a[1], "strip") : NULL;
	const char *b = s->s, *e = b + s->len;
	while (left && b < e) {
		int n = utf8_len(b, e);
		if (set ? !in_set(set, b, n) : !is_space(*b))
			break;
		b += n;
	}
	while (right && b < e) {
		const char *p = e - 1;
		while (p > b && (*p & 0xc0) == 0x80)
			p--;
		if (set ? !in_set(set, p, e - p) : !is_space(*p))
			break;
		e = p;
	}
	return e - b == s->len && TYPE(a[0]) == &t_str ? a[0] : mk_strn(b, e - b);
}
FN(str_strip) { return do_strip(argc, a, true, true); }
FN(str_lstrip) { return do_strip(argc, a, true, false); }
FN(str_rstrip) { return do_strip(argc, a, false, true); }

static Val do_split(int argc, Val *a, bool right)
{
	Str *s = SELF(Str), *sep = NARG(1) && a[1] != None ? need_str(a[1], "split") : NULL;
	int64_t max = NARG(2) ? int_val(a[2], "maxsplit") : -1;
	if (max < 0)
		max = INT64_MAX;
	Val r = mk_list(0);
	List *l = AS(List, r);
	const char *p = s->s;
	int64_t b = 0, e = s->len;
	if (sep && sep->len == 0)
		raise(&e_ValueError, "empty separator");
	if (!right) {
		if (sep) {
			int64_t i;
			while (max-- > 0 && (i = find_in(p, b, e, sep, false)) >= 0) {
				list_push(l, mk_strn(p + b, i - b));
				b = i + sep->len;
			}
			list_push(l, mk_strn(p + b, e - b));
			return r;
		}
		for (;;) {
			while (b < e && is_space(p[b]))
				b++;
			if (b >= e)
				return r;
			int64_t i = b;
			if (max-- <= 0) {
				while (e > b && is_space(p[e - 1]))
					e--;
				i = e;
			} else {
				while (i < e && !is_space(p[i]))
					i++;
			}
			list_push(l, mk_strn(p + b, i - b));
			b = i;
		}
	}
	if (sep) {
		int64_t i;
		while (max-- > 0 && (i = find_in(p, b, e, sep, true)) >= 0) {
			list_push(l, mk_strn(p + i + sep->len, e - i - sep->len));
			e = i;
		}
		list_push(l, mk_strn(p + b, e - b));
	} else {
		for (;;) {
			while (e > b && is_space(p[e - 1]))
				e--;
			if (b >= e)
				break;
			int64_t i = e;
			if (max-- <= 0) {
				while (b < e && is_space(p[b]))
					b++;
				i = b;
			} else {
				while (i > b && !is_space(p[i - 1]))
					i--;
			}
			list_push(l, mk_strn(p + i, e - i));
			e = i;
		}
	}
	for (size_t i = 0, j = l->n; i + 1 < j; i++) {
		Val t = l->a[i];
		l->a[i] = l->a[--j], l->a[j] = t;
	}
	return r;
}
FN(str_split) { return do_split(argc, a, false); }
FN(str_rsplit) { return do_split(argc, a, true); }

FN(str_splitlines)
{
	Str *s = SELF(Str);
	bool keep = NARG(1) && is_true(a[1]);
	Val r = mk_list(0);
	for (uint32_t i = 0; i < s->len;) {
		uint32_t b = i;
		while (i < s->len && s->s[i] != '\n' && s->s[i] != '\r')
			i++;
		uint32_t e = i;
		if (i < s->len)
			i += s->s[i] == '\r' && i + 1 < s->len && s->s[i + 1] == '\n' ? 2 : 1;
		list_push(AS(List, r), mk_strn(s->s + b, (keep ? i : e) - b));
	}
	return r;
}

static Val do_partition(Val *a, bool last)
{
	Str *s = SELF(Str), *sep = need_str(a[1], "partition");
	if (!sep->len)
		raise(&e_ValueError, "empty separator");
	int64_t i = find_in(s->s, 0, s->len, sep, last);
	Tuple *t = AS(Tuple, mk_tuple(3));
	if (i < 0) {
		t->a[0] = t->a[1] = t->a[2] = mk_strn("", 0);
		t->a[last ? 2 : 0] = a[0];
	} else {
		t->a[0] = mk_strn(s->s, i), t->a[1] = a[1];
		t->a[2] = mk_strn(s->s + i + sep->len, s->len - i - sep->len);
	}
	return (Val)t;
}
FN(str_partition) { return do_partition(a, false); }
FN(str_rpartition) { return do_partition(a, true); }

FN(str_join)
{
	Str *sep = SELF(Str);
	List *l = AS(List, IS(a[1], K_LIST) && !TYPE(a[1])->user ? a[1] : to_list(a[1]));
	size_t total = 0;
	for (size_t i = 0; i < l->n; i++) {
		if (!IS(l->a[i], K_STR))
			raise(&e_TypeError, "sequence item %d: expected str instance, %s found", (int)i, type_name(l->a[i]));
		total += AS(Str, l->a[i])->len + (i ? sep->len : 0);
	}
	Str *r = str_alloc(total);
	char *p = r->s;
	for (size_t i = 0; i < l->n; i++) {
		if (i)
			mcopy(p, sep->s, sep->len), p += sep->len;
		mcopy(p, STR(l->a[i]), AS(Str, l->a[i])->len), p += AS(Str, l->a[i])->len;
	}
	return str_done(r);
}

FN(str_replace)
{
	Str *s = SELF(Str), *x = need_str(a[1], "replace"), *y = need_str(a[2], "replace");
	int64_t max = NARG(3) ? int_val(a[3], "count") : -1, b = 0, i;
	Buf r = {0};
	if (max < 0)
		max = INT64_MAX;
	if (x->len == 0) { // 在每个字符之间插入
		for (; max-- > 0; b += i) {
			buf_str(&r, (Val)y);
			if (b >= s->len)
				return buf_val(&r);
			i = utf8_len(s->s + b, s->s + s->len);
			buf_put(&r, s->s + b, i);
		}
	}
	while (x->len && max-- > 0 && (i = find_in(s->s, b, s->len, x, false)) >= 0) {
		buf_put(&r, s->s + b, i - b);
		buf_str(&r, (Val)y);
		b = i + x->len;
	}
	if (b == 0 && TYPE(a[0]) == &t_str)
		return a[0];
	buf_put(&r, s->s + b, s->len - b);
	return buf_val(&r);
}

static Val justify(int argc, Val *a, char how)
{
	Str *s = SELF(Str);
	int64_t w = int_val(a[1], "width"), n = w - (int64_t)s->nch;
	Val fill = NARG(2) ? a[2] : mk_str(" ");
	if (!IS(fill, K_STR) || AS(Str, fill)->nch != 1)
		raise(&e_TypeError, "The fill character must be exactly one character long");
	if (n <= 0)
		return mk_strn(s->s, s->len);
	int64_t left = how == 'l' ? 0 : how == 'r' ? n : n / 2 + (n & w & 1);
	Buf b = {0};
	for (int64_t i = 0; i < left; i++)
		buf_str(&b, fill);
	buf_str(&b, a[0]);
	for (int64_t i = left; i < n; i++)
		buf_str(&b, fill);
	return buf_val(&b);
}
FN(str_ljust) { return justify(argc, a, 'l'); }
FN(str_rjust) { return justify(argc, a, 'r'); }
FN(str_center) { return justify(argc, a, 'c'); }
FN(str_zfill)
{
	Str *s = SELF(Str);
	int64_t n = int_val(a[1], "width") - (int64_t)s->nch;
	Buf b = {0};
	int sign = s->len && (s->s[0] == '-' || s->s[0] == '+');
	buf_put(&b, s->s, sign);
	buf_fill(&b, '0', n);
	buf_put(&b, s->s + sign, s->len - sign);
	return buf_val(&b);
}

FN(str_expandtabs)
{
	Str *s = SELF(Str);
	int64_t tab = NARG(1) ? int_val(a[1], "tabsize") : 8, col = 0;
	Buf b = {0};
	for (uint32_t i = 0; i < s->len; i++) {
		char c = s->s[i];
		if (c == '\t') {
			int64_t n = tab > 0 ? tab - col % tab : 0;
			buf_fill(&b, ' ', n);
			col += n;
		} else {
			buf_putc(&b, c);
			col = c == '\n' || c == '\r' ? 0 : col + ((c & 0xc0) != 0x80);
		}
	}
	return buf_val(&b);
}

Val str_format(Str *fmt, int argc, Val *argv, Val kw);
FN(m_str_format) { return str_format(SELF(Str), argc - 1, a + 1, (Val)kw); }
FN(str_format_map) { return str_format(SELF(Str), 0, NULL, a[1]); }

FN(str_maketrans)
{
	Val d = mk_dict();
	int c;
	if (argc == 1) {
		if (!IS(a[0], K_DICT))
			raise(&e_TypeError, "if you give only one argument to maketrans it must be a dict");
		uint32_t pos = 0;
		for (DEnt *e; dict_next(AS(Dict, a[0]), &pos, &e);)
			dict_set(AS(Dict, d), IS(e->k, K_STR) ? SM(utf8_get(STR(e->k), &c)) : e->k, e->v);
		return d;
	}
	Str *x = need_str(a[0], "maketrans"), *y = need_str(a[1], "maketrans");
	if (x->nch != y->nch)
		raise(&e_ValueError, "the first two maketrans arguments must have equal length");
	for (uint32_t i = 0, j = 0; i < x->len;) {
		uint32_t k = utf8_get(x->s + i, &c);
		i += c;
		dict_set(AS(Dict, d), SM(k), SM(utf8_get(y->s + j, &c)));
		j += c;
	}
	if (NARG(2))
		for (Str *z = need_str(a[2], "maketrans"), *e = NULL; !e; e = z)
			for (uint32_t i = 0; i < z->len; i += c)
				dict_set(AS(Dict, d), SM(utf8_get(z->s + i, &c)), None);
	return d;
}

FN(str_translate)
{
	Str *s = SELF(Str);
	Buf b = {0};
	for (uint32_t i = 0; i < s->len;) {
		int n;
		uint32_t c = utf8_get(s->s + i, &n);
		Val v = IS(a[1], K_DICT) ? dict_get(AS(Dict, a[1]), SM(c)) : 0;
		if (!v)
			buf_put(&b, s->s + i, n);
		else if (IS(v, K_STR))
			buf_str(&b, v);
		else if (v != None) {
			char t[4];
			buf_put(&b, t, utf8_put(t, (uint32_t)int_val(v, "character")));
		}
		i += n;
	}
	return buf_val(&b);
}

static const BDef str_defs[] = {
	{"__new__", str_new, 1, 4, "cls,object,encoding,errors"}, {"find", str_find, 2, 4, 0}, {"rfind", str_rfind, 2, 4, 0}, {"index", str_index, 2, 4, 0},
	{"rindex", str_rindex, 2, 4, 0}, {"count", str_count, 2, 4, 0}, {"startswith", str_startswith, 2, 4, 0},
	{"endswith", str_endswith, 2, 4, 0}, {"removeprefix", str_removeprefix, 2, 2, 0}, {"removesuffix", str_removesuffix, 2, 2, 0},
	{"upper", str_upper, 1, 1, 0}, {"lower", str_lower, 1, 1, 0}, {"casefold", str_lower, 1, 1, 0}, {"swapcase", str_swapcase, 1, 1, 0},
	{"title", str_title, 1, 1, 0}, {"capitalize", str_capitalize, 1, 1, 0}, {"isspace", str_isspace, 1, 1, 0},
	{"isdigit", str_isdigit, 1, 1, 0}, {"isdecimal", str_isdigit, 1, 1, 0}, {"isnumeric", str_isdigit, 1, 1, 0},
	{"isalpha", str_isalpha, 1, 1, 0}, {"isalnum", str_isalnum, 1, 1, 0}, {"isprintable", str_isprintable, 1, 1, 0}, {"isascii", str_isascii, 1, 1, 0},
	{"isidentifier", str_isidentifier, 1, 1, 0}, {"isupper", str_isupper, 1, 1, 0}, {"islower", str_islower, 1, 1, 0},
	{"istitle", str_istitle, 1, 1, 0}, {"strip", str_strip, 1, 2, 0}, {"lstrip", str_lstrip, 1, 2, 0}, {"rstrip", str_rstrip, 1, 2, 0},
	{"split", str_split, 1, 3, "self,sep,maxsplit"}, {"rsplit", str_rsplit, 1, 3, "self,sep,maxsplit"},
	{"splitlines", str_splitlines, 1, 2, "self,keepends"}, {"partition", str_partition, 2, 2, 0}, {"rpartition", str_rpartition, 2, 2, 0},
	{"join", str_join, 2, 2, 0}, {"replace", str_replace, 3, 4, 0}, {"ljust", str_ljust, 2, 3, 0}, {"rjust", str_rjust, 2, 3, 0},
	{"center", str_center, 2, 3, 0}, {"zfill", str_zfill, 2, 2, 0}, {"expandtabs", str_expandtabs, 1, 2, "self,tabsize"},
	{"format", m_str_format, 1, -1, 0}, {"format_map", str_format_map, 2, 2, 0}, {"translate", str_translate, 2, 2, 0},
	SIZED, CMPS, {"__getitem__", c_getitem, 2, 2, 0}, {"__add__", b_add, 2, 2, 0}, {"__mul__", b_mul, 2, 2, 0}, {"__mod__", b_mod, 2, 2, 0}, {0},
};
static const BDef str_maketrans_def = {"maketrans", str_maketrans, 1, 3, 0};

/* ---------------- list 与 tuple ---------------- */

FN(list_new)
{
	List *l = new_obj(AS(Type, a[0]), sizeof(List));
	return (Val)l;
}
FN(list_init)
{
	SELF(List)->n = 0;
	if (argc > 1) {
		List *l = AS(List, to_list(a[1]));
		SELF(List)->a = l->a, SELF(List)->n = l->n, SELF(List)->cap = l->cap;
	}
	return None;
}
FN(list_append) { list_push(SELF(List), a[1]); return None; }
FN(list_extend)
{
	Val src = a[1] == a[0] ? to_list(a[1]) : a[1], it = get_iter(src), v;
	while (iter_next(it, &v))
		list_push(SELF(List), v);
	return None;
}
FN(list_insert)
{
	List *l = SELF(List);
	int64_t i = int_val(a[1], "index"), n = l->n;
	i = i < 0 ? (i + n < 0 ? 0 : i + n) : i > n ? n : i;
	list_push(l, None);
	mcopy(l->a + i + 1, l->a + i, (n - i) * sizeof(Val));
	l->a[i] = a[2];
	return None;
}
FN(list_pop)
{
	List *l = SELF(List);
	int64_t i = NARG(1) ? int_val(a[1], "index") : -1;
	if (l->n == 0)
		raise(&e_IndexError, "pop from empty list");
	if (i < 0)
		i += l->n;
	if (i < 0 || (size_t)i >= l->n)
		raise(&e_IndexError, "pop index out of range");
	Val v = l->a[i];
	mcopy(l->a + i, l->a + i + 1, (l->n - i - 1) * sizeof(Val));
	l->n--;
	return v;
}
static int64_t seq_index(Val *arr, int64_t n, int argc, Val *a, const char *msg)
{
	int64_t b = NARG(2) ? int_val(a[2], "index") : 0, e = NARG(3) ? int_val(a[3], "index") : n;
	b = b < 0 ? (b + n < 0 ? 0 : b + n) : b;
	e = e < 0 ? e + n : e > n ? n : e;
	for (int64_t i = b; i < e; i++)
		if (arr[i] == a[1] || equal(arr[i], a[1]))
			return i;
	raise(&e_ValueError, msg, a[1]);
}
FN(list_index) { return SM(seq_index(SELF(List)->a, SELF(List)->n, argc, a, "%R is not in list")); }
FN(tuple_index) { return SM(seq_index(SELF(Tuple)->a, SELF(Tuple)->n, argc, a, "tuple.index(x): x not in tuple")); }
static Val seq_count(Val *arr, size_t n, Val x)
{
	int64_t c = 0;
	for (size_t i = 0; i < n; i++)
		c += arr[i] == x || equal(arr[i], x);
	return SM(c);
}
FN(list_count) { return seq_count(SELF(List)->a, SELF(List)->n, a[1]); }
FN(tuple_count) { return seq_count(SELF(Tuple)->a, SELF(Tuple)->n, a[1]); }
FN(list_remove)
{
	List *l = SELF(List);
	int64_t i = seq_index(l->a, l->n, 2, a, "list.remove(x): x not in list");
	mcopy(l->a + i, l->a + i + 1, (l->n - i - 1) * sizeof(Val));
	l->n--;
	return None;
}
FN(list_clear) { SELF(List)->n = 0; return None; }
FN(list_copy) { return to_list(a[0]); }
FN(list_reverse)
{
	List *l = SELF(List);
	for (size_t i = 0, j = l->n; i + 1 < j; i++) {
		Val t = l->a[i];
		l->a[i] = l->a[--j], l->a[j] = t;
	}
	return None;
}

/* 稳定的归并排序; v跟着键k一起移动 (没有key函数时v为NULL) */
static void merge_sort(Val *k, Val *v, Val *tk, Val *tv, size_t n, bool rev)
{
	if (n <= 8) {
		for (size_t i = 1; i < n; i++) {
			Val x = k[i], y = v ? v[i] : 0;
			size_t j = i;
			for (; j > 0 && (rev ? less(k[j - 1], x) : less(x, k[j - 1])); j--) {
				k[j] = k[j - 1];
				if (v)
					v[j] = v[j - 1];
			}
			k[j] = x;
			if (v)
				v[j] = y;
		}
		return;
	}
	size_t m = n / 2;
	merge_sort(k, v, tk, tv, m, rev);
	merge_sort(k + m, v ? v + m : NULL, tk, tv, n - m, rev);
	if (!(rev ? less(k[m - 1], k[m]) : less(k[m], k[m - 1])))
		return;
	mcopy(tk, k, m * sizeof(Val));
	if (v)
		mcopy(tv, v, m * sizeof(Val));
	size_t i = 0, j = m, w = 0;
	while (i < m && j < n) {
		bool right = rev ? less(tk[i], k[j]) : less(k[j], tk[i]);
		k[w] = right ? k[j] : tk[i];
		if (v)
			v[w] = right ? v[j] : tv[i];
		right ? j++ : i++;
		w++;
	}
	for (; i < m; i++, w++) {
		k[w] = tk[i];
		if (v)
			v[w] = tv[i];
	}
}

void list_sort(List *l, Val key, bool rev)
{
	size_t n = l->n;
	/* 在副本上排序: 比较函数里可能抛出异常, 也可能修改这个列表 */
	Val *v = gc_alloc((n + 1) * sizeof(Val)), *k = v, *tk = gc_alloc((n / 2 + 1) * sizeof(Val)), *tv = NULL;
	mcopy(v, l->a, n * sizeof(Val));
	if (key && key != None) {
		k = gc_alloc((n + 1) * sizeof(Val));
		tv = gc_alloc((n / 2 + 1) * sizeof(Val));
		for (size_t i = 0; i < n; i++)
			k[i] = call1(key, v[i]);
	}
	merge_sort(k, k == v ? NULL : v, tk, tv, n, rev);
	l->a = v, l->n = n, l->cap = n + 1;
}
FN(m_list_sort)
{
	list_sort(SELF(List), NARG(1) ? a[1] : 0, NARG(2) && is_true(a[2]));
	return None;
}
FN(b_iadd) { return binop_native(B_ADD, a[0], a[1], true); }

static const BDef list_defs[] = {
	{"__new__", list_new, 1, -1, 0}, {"__init__", list_init, 1, 2, 0}, {"append", list_append, 2, 2, 0}, {"extend", list_extend, 2, 2, 0},
	{"insert", list_insert, 3, 3, 0}, {"pop", list_pop, 1, 2, 0}, {"index", list_index, 2, 4, 0}, {"count", list_count, 2, 2, 0},
	{"remove", list_remove, 2, 2, 0}, {"clear", list_clear, 1, 1, 0}, {"copy", list_copy, 1, 1, 0}, {"reverse", list_reverse, 1, 1, 0},
	{"sort", m_list_sort, 1, 3, "self,key,reverse"}, SIZED, CMPS, {"__getitem__", c_getitem, 2, 2, 0}, {"__setitem__", c_setitem, 3, 3, 0},
	{"__delitem__", c_delitem, 2, 2, 0}, {"__add__", b_add, 2, 2, 0}, {"__mul__", b_mul, 2, 2, 0}, {"__iadd__", b_iadd, 2, 2, 0}, {0},
};

FN(tuple_new) { return as_subclass(argc > 1 ? to_tuple(a[1]) : mk_tuple(0), AS(Type, a[0]), &t_tuple); }
static const BDef tuple_defs[] = {
	{"__new__", tuple_new, 1, 2, 0}, {"index", tuple_index, 2, 4, 0}, {"count", tuple_count, 2, 2, 0}, SIZED, CMPS,
	{"__getitem__", c_getitem, 2, 2, 0}, {"__add__", b_add, 2, 2, 0}, {"__mul__", b_mul, 2, 2, 0}, {0},
};

/* ---------------- dict ---------------- */

FN(dict_new) { return (Val)new_obj(AS(Type, a[0]), sizeof(Dict)); }
FN(m_dict_update)
{
	if (argc > 2)
		raise(&e_TypeError, "dict expected at most 1 argument, got %d", argc - 1);
	if (argc > 1)
		dict_update(SELF(Dict), a[1]);
	if (kw)
		dict_update(SELF(Dict), (Val)kw);
	return None;
}
FN(m_dict_get)
{
	Val v = dict_get(SELF(Dict), a[1]);
	return v ? v : NARG(2) ? a[2] : None;
}
FN(dict_setdefault)
{
	Val v = dict_get(SELF(Dict), a[1]);
	if (!v)
		dict_set(SELF(Dict), a[1], v = NARG(2) ? a[2] : None);
	return v;
}
FN(dict_pop)
{
	Val v = dict_get(SELF(Dict), a[1]);
	if (!v) {
		if (NARG(2))
			return a[2];
		raise_val(&e_KeyError, a[1]);
	}
	dict_del(SELF(Dict), a[1]);
	return v;
}
FN(dict_popitem)
{
	Dict *d = SELF(Dict);
	if (!d->live)
		raise(&e_KeyError, "popitem(): dictionary is empty");
	uint32_t i = d->used;
	while (!d->e[i - 1].k)
		i--;
	Val r = mk_tuple2(d->e[i - 1].k, d->e[i - 1].v);
	dict_del(d, d->e[i - 1].k);
	return r;
}
static Val view(Val d, int what)
{
	View *v = new_obj(&t_view, sizeof(View));
	v->d = AS(Dict, d);
	v->what = what;
	return (Val)v;
}
FN(dict_keys) { return view(a[0], 0); }
FN(dict_values) { return view(a[0], 1); }
FN(dict_items) { return view(a[0], 2); }
FN(m_dict_clear) { dict_clear(SELF(Dict)); return None; }
FN(m_dict_copy) { return (Val)dict_copy(SELF(Dict), &t_dict); }
FN(dict_fromkeys)
{
	Val d = a[0] == (Val)&t_dict ? mk_dict() : call0(a[0]), it = get_iter(a[1]), x;
	while (iter_next(it, &x))
		set_item(d, x, NARG(2) ? a[2] : None);
	return d;
}

static const BDef dict_defs[] = {
	{"__new__", dict_new, 1, -1, 0}, {"__init__", m_dict_update, 1, -1, 0}, {"update", m_dict_update, 1, -1, 0}, {"get", m_dict_get, 2, 3, 0},
	{"setdefault", dict_setdefault, 2, 3, 0}, {"pop", dict_pop, 2, 3, 0}, {"popitem", dict_popitem, 1, 1, 0}, {"keys", dict_keys, 1, 1, 0},
	{"values", dict_values, 1, 1, 0}, {"items", dict_items, 1, 1, 0}, {"clear", m_dict_clear, 1, 1, 0}, {"copy", m_dict_copy, 1, 1, 0},
	SIZED, {"__getitem__", c_getitem, 2, 2, 0}, {"__setitem__", c_setitem, 3, 3, 0}, {"__delitem__", c_delitem, 2, 2, 0},
	{"__or__", b_or, 2, 2, 0}, {0},
};
static const BDef dict_fromkeys_def = {"fromkeys", dict_fromkeys, 2, 3, 0};

/* ---------------- set ---------------- */

static void set_fill(Dict *d, Val src)
{
	Val it = get_iter(src), x;
	while (iter_next(it, &x))
		dict_set(d, x, None);
}
static Val to_set(Val v)
{
	if (IS(v, K_SET))
		return v;
	Val s = mk_set(&t_set);
	set_fill(AS(Dict, s), v);
	return s;
}
FN(set_new) { return mk_set(AS(Type, a[0])); }
FN(set_init)
{
	dict_clear(SELF(Dict));
	if (argc > 1)
		set_fill(SELF(Dict), a[1]);
	return None;
}
FN(frozen_new)
{
	Val s = mk_set(AS(Type, a[0]));
	if (argc > 1)
		set_fill(AS(Dict, s), a[1]);
	return s;
}
FN(set_add) { dict_set(SELF(Dict), a[1], None); return None; }
FN(set_discard) { dict_del(SELF(Dict), a[1]); return None; }
FN(set_remove)
{
	if (!dict_del(SELF(Dict), a[1]))
		raise_val(&e_KeyError, a[1]);
	return None;
}
FN(set_pop)
{
	uint32_t pos = 0;
	DEnt *e;
	if (!dict_next(SELF(Dict), &pos, &e))
		raise(&e_KeyError, "pop from an empty set");
	Val k = e->k;
	dict_del(SELF(Dict), k);
	return k;
}
FN(set_copy) { return (Val)dict_copy(SELF(Dict), TYPE(a[0])->user ? &t_set : TYPE(a[0])); }
static Val set_many(int argc, Val *a, int op)
{
	Val r = (Val)dict_copy(SELF(Dict), TYPE(a[0])->user ? &t_set : TYPE(a[0]));
	for (int i = 1; i < argc; i++)
		r = binop_native(op, r, to_set(a[i]), false);
	return r;
}
FN(set_union) { return set_many(argc, a, B_OR); }
FN(set_inter) { return set_many(argc, a, B_AND); }
FN(set_diff) { return set_many(argc, a, B_SUB); }
FN(set_symdiff) { return set_many(argc, a, B_XOR); }
static Val set_assign(Val self, Val r)
{
	Dict *d = AS(Dict, self), *s = AS(Dict, r);
	d->e = s->e, d->ix = s->ix, d->used = s->used, d->live = s->live, d->ecap = s->ecap, d->mask = s->mask;
	return None;
}
FN(set_update) { return set_assign(a[0], set_many(argc, a, B_OR)); }
FN(set_inter_update) { return set_assign(a[0], set_many(argc, a, B_AND)); }
FN(set_diff_update) { return set_assign(a[0], set_many(argc, a, B_SUB)); }
FN(set_symdiff_update) { return set_assign(a[0], set_many(argc, a, B_XOR)); }
FN(set_issubset) { return compare(C_LE, (Val)dict_copy(SELF(Dict), &t_set), to_set(a[1])); }
FN(set_issuperset) { return compare(C_GE, (Val)dict_copy(SELF(Dict), &t_set), to_set(a[1])); }
FN(set_isdisjoint) { return BOOL(length_native(set_many(2, a, B_AND)) == 0); }

#define SET_COMMON {"copy", set_copy, 1, 1, 0}, {"union", set_union, 1, -1, 0}, {"intersection", set_inter, 1, -1, 0}, \
	{"difference", set_diff, 1, -1, 0}, {"symmetric_difference", set_symdiff, 2, 2, 0}, {"issubset", set_issubset, 2, 2, 0}, \
	{"issuperset", set_issuperset, 2, 2, 0}, {"isdisjoint", set_isdisjoint, 2, 2, 0}, SIZED, CMPS, {"__and__", b_and, 2, 2, 0}, \
	{"__or__", b_or, 2, 2, 0}, {"__xor__", b_xor, 2, 2, 0}, {"__sub__", b_sub, 2, 2, 0}
static const BDef set_defs[] = {
	{"__new__", set_new, 1, -1, 0}, {"__init__", set_init, 1, 2, 0}, {"add", set_add, 2, 2, 0}, {"discard", set_discard, 2, 2, 0},
	{"remove", set_remove, 2, 2, 0}, {"pop", set_pop, 1, 1, 0}, {"clear", m_dict_clear, 1, 1, 0}, {"update", set_update, 1, -1, 0},
	{"intersection_update", set_inter_update, 1, -1, 0}, {"difference_update", set_diff_update, 1, -1, 0},
	{"symmetric_difference_update", set_symdiff_update, 2, 2, 0}, SET_COMMON, {0},
};
static const BDef frozenset_defs[] = {{"__new__", frozen_new, 1, 2, 0}, SET_COMMON, {0}};

/* ---------------- range、slice ---------------- */

FN(range_new)
{
	Val v[3] = {SM(0), 0, SM(1)};
	if (argc == 2)
		v[1] = a[1];
	else
		for (int i = 1; i < argc; i++)
			v[i - 1] = a[i];
	for (int i = 0; i < 3; i++) {
		Val f = find_special(v[i], "__index__");
		if (f)
			v[i] = call0(f);
		if (!IS(v[i], K_INT) && !IS(v[i], K_BOOL))
			raise(&e_TypeError, "'%s' object cannot be interpreted as an integer", type_name(v[i]));
		v[i] = int_add(v[i], SM(0));
	}
	int s = int_sign(v[2]);
	if (s == 0)
		raise(&e_ValueError, "range() arg 3 must not be zero");
	Range *r = new_obj(&t_range, sizeof(Range));
	r->start = v[0], r->stop = v[1], r->step = v[2];
	Val span = s > 0 ? int_sub(v[1], v[0]) : int_sub(v[0], v[1]), q, m;
	r->len = SM(0);
	if (int_sign(span) > 0) {
		int_divmod(int_sub(span, SM(1)), s > 0 ? v[2] : int_neg(v[2]), &q, &m);
		r->len = int_add(q, SM(1));
	}
	return (Val)r;
}
FN(range_index)
{
	Range *r = SELF(Range);
	Val q, m;
	if (!IS(a[1], K_INT) || !contains_native(a[0], a[1]))
		raise(&e_ValueError, "%R is not in range", a[1]);
	int_divmod(int_sub(a[1], r->start), r->step, &q, &m);
	return q;
}
FN(range_count) { return SM(contains_native(a[0], a[1])); }
static const BDef range_defs[] = {
	{"__new__", range_new, 2, 4, 0}, {"index", range_index, 2, 2, 0}, {"count", range_count, 2, 2, 0}, SIZED, {"__getitem__", c_getitem, 2, 2, 0}, {0},
};

FN(slice_new)
{
	if (argc == 2)
		return mk_slice(None, a[1], None);
	return mk_slice(a[1], a[2], NARG(3) ? a[3] : None);
}
FN(slice_indices)
{
	int64_t start, step, n = int_val(a[1], "length"), cnt = slice_bounds(SELF(Slice), n, &start, &step);
	Tuple *t = AS(Tuple, mk_tuple(3));
	t->a[0] = mk_int(start), t->a[1] = mk_int(start + cnt * step), t->a[2] = mk_int(step);
	return (Val)t;
}
static const BDef slice_defs[] = {{"__new__", slice_new, 2, 4, 0}, {"indices", slice_indices, 2, 2, 0}, {0}};

/* ---------------- 迭代器、生成器、视图 ---------------- */

static Val set_next(Val v, bool more) // 生成器给出值; 或者结束, v是返回值
{
	if (more)
		return v;
	if (v != None)
		raise_val(&e_StopIteration, v);
	raise(&e_StopIteration, "");
}
FN(gen_send) { Val v; bool m = gen_resume(SELF(Gen), a[1], &v); return set_next(v, m); }
FN(m_gen_next) { Val v; bool m = gen_resume(SELF(Gen), None, &v); return set_next(v, m); }
FN(m_gen_throw)
{
	Val e = a[1], v;
	if (IS(e, K_TYPE))
		e = call(e, NARG(2) && a[2] != None, a + 2, NULL);
	if (!IS(e, K_EXC))
		raise(&e_TypeError, "exceptions must be classes or instances deriving from BaseException, not %s", type_name(e));
	bool m = gen_throw(SELF(Gen), e, &v);
	return set_next(v, m);
}
FN(m_gen_close) { gen_close(SELF(Gen)); return None; }
static const BDef gen_defs[] = {
	{"send", gen_send, 2, 2, 0}, {"throw", m_gen_throw, 2, 4, 0}, {"close", m_gen_close, 1, 1, 0}, {"__next__", m_gen_next, 1, 1, 0},
	{"__iter__", c_iter, 1, 1, 0}, {0},
};
static const BDef iter_defs[] = {{"__next__", c_next, 1, 1, 0}, {"__iter__", c_iter, 1, 1, 0}, {0}};
FN(view_isdisjoint) { return BOOL(length(binop(B_AND, to_set(a[0]), to_set(a[1]), false)) == 0); }
static const BDef view_defs[] = {SIZED, CMPS, {"isdisjoint", view_isdisjoint, 2, 2, 0}, {0}};

/* ---------------- property、staticmethod、classmethod、super、type ---------------- */

FN(property_new)
{
	Property *p = new_obj(&t_property, sizeof(Property));
	p->get = NARG(1) ? a[1] : None, p->set = NARG(2) ? a[2] : None, p->del = NARG(3) ? a[3] : None;
	return (Val)p;
}
static Val property_with(Val self, int which, Val f)
{
	Property *p = new_obj(&t_property, sizeof(Property));
	*p = *AS(Property, self);
	*(which == 0 ? &p->get : which == 1 ? &p->set : &p->del) = f;
	return (Val)p;
}
FN(property_getter) { return property_with(a[0], 0, a[1]); }
FN(property_setter) { return property_with(a[0], 1, a[1]); }
FN(property_deleter) { return property_with(a[0], 2, a[1]); }
static const BDef property_defs[] = {
	{"__new__", property_new, 1, 5, "cls,fget,fset,fdel,doc"}, {"getter", property_getter, 2, 2, 0}, {"setter", property_setter, 2, 2, 0},
	{"deleter", property_deleter, 2, 2, 0}, {0},
};

FN(wrap_new)
{
	Wrap *w = new_obj(AS(Type, a[0]), sizeof(Wrap));
	w->fn = a[1];
	return (Val)w;
}
static const BDef wrap_defs[] = {{"__new__", wrap_new, 2, 2, 0}, {0}};

FN(super_new)
{
	if (argc != 3)
		raise(&e_RuntimeError, "super(): no arguments");
	if (!IS(a[1], K_TYPE))
		raise(&e_TypeError, "super() argument 1 must be type, not %s", type_name(a[1]));
	if (!is_subtype(TYPE(a[2]), AS(Type, a[1])) && !(IS(a[2], K_TYPE) && is_subtype(AS(Type, a[2]), AS(Type, a[1]))))
		raise(&e_TypeError, "super(type, obj): obj must be an instance or subtype of type");
	Super *s = new_obj(&t_super, sizeof(Super));
	s->cls = AS(Type, a[1]);
	s->self = a[2];
	return (Val)s;
}
static const BDef super_defs[] = {{"__new__", super_new, 1, 3, 0}, {0}};

FN(type_new)
{
	if (argc != 4 || !IS(a[1], K_STR) || !IS(a[2], K_TUPLE) || !IS(a[3], K_DICT))
		raise(&e_TypeError, "type() takes 1 or 3 arguments");
	Dict *d = dict_copy(AS(Dict, a[3]), &t_dict);
	if (!dget(d, "__module__"))
		dset(d, "__module__", mk_str("__main__"));
	return (Val)mk_type(intern_str(AS(Str, a[1])), a[2], d);
}
FN(type_mro) { return to_list(SELF(Type)->mro); }
static const BDef type_defs[] = {{"__new__", type_new, 2, 4, 0}, {"mro", type_mro, 1, 1, 0}, {0}};

/* ---------------- 异常 ---------------- */

FN(exc_new)
{
	Val args = mk_tuple(argc - 1);
	mcopy(AS(Tuple, args)->a, a + 1, (argc - 1) * sizeof(Val));
	Val e = mk_exc(AS(Type, a[0]), args);
	if (exc_is(e, &e_OSError) && argc >= 3) {
		Dict *d = AS(Obj, e)->dict = AS(Dict, mk_dict());
		dset(d, "errno", a[1]), dset(d, "strerror", a[2]), dset(d, "filename", argc > 3 ? a[3] : None);
		if (argc > 3) { // args只保留前两个
			args = mk_tuple2(a[1], a[2]);
			AS(Exc, e)->args = args;
		}
	}
	return e;
}
FN(exc_init)
{
	if (argc == 1 && AS(Tuple, SELF(Exc)->args)->n == 0)
		return None;
	if (exc_is(a[0], &e_OSError))
		return None;
	Val args = mk_tuple(argc - 1);
	mcopy(AS(Tuple, args)->a, a + 1, (argc - 1) * sizeof(Val));
	SELF(Exc)->args = args;
	return None;
}
FN(exc_with_tb) { return a[0]; }
static const BDef exc_defs[] = {{"__new__", exc_new, 1, -1, 0}, {"__init__", exc_init, 1, -1, 0}, {"with_traceback", exc_with_tb, 2, 2, 0}, {0}};

/* ---------------- 文件 ---------------- */

static File *file_check(Val v, char mode)
{
	File *f = AS(File, v);
	if (f->fd < 0)
		raise(&e_ValueError, "I/O operation on closed file.");
	if (mode == 'r' ? f->mode != 'r' : f->mode == 'r')
		raise(&e_OSError, mode == 'r' ? "not readable" : "not writable");
	return f;
}

static bool file_fill(File *f) // 缓冲区读完时再读一块; 到达末尾返回false
{
	if (f->pos < f->len)
		return true;
	if (f->eof)
		return false;
	if (f->fd == 0)
		out_flush();
	if (!f->buf)
		f->buf = gc_atomic(4096);
	long n = os_read(f->fd, f->buf, 4096);
	if (take_interrupt())
		raise(&e_KeyboardInterrupt, "");
	f->pos = 0, f->len = n > 0 ? n : 0;
	f->eof = n <= 0 && f->fd != 0; // 终端上Ctrl-D之后还可以继续输入
	return n > 0;
}

Val file_readline(File *f)
{
	Buf b = {0};
	file_check((Val)f, 'r');
	while (file_fill(f)) {
		size_t i = f->pos;
		while (i < f->len && f->buf[i] != '\n')
			i++;
		bool nl = i < f->len;
		buf_put(&b, f->buf + f->pos, i + nl - f->pos);
		f->pos = i + nl;
		if (nl)
			break;
	}
	return buf_val(&b);
}
FN(m_file_readline) { return file_readline(SELF(File)); }
FN(file_read)
{
	File *f = file_check(a[0], 'r');
	Buf b = {0};
	int64_t left = NARG(1) && a[1] != None ? int_val(a[1], "size") : -1;
	while (left != 0 && file_fill(f)) {
		size_t n = f->len - f->pos;
		if (left > 0) { // 按字符计数
			size_t i = f->pos;
			while (i < f->len && left > 0)
				i += utf8_len(f->buf + i, f->buf + f->len), left--;
			n = i - f->pos;
		}
		buf_put(&b, f->buf + f->pos, n);
		f->pos += n;
	}
	return buf_val(&b);
}
FN(file_readlines)
{
	Val r = mk_list(0), s;
	while (AS(Str, s = file_readline(SELF(File)))->len)
		list_push(AS(List, r), s);
	return r;
}
static void file_flush(File *f)
{
	if (f->fd == 1) {
		out_flush();
		return;
	}
	for (size_t done = 0; f->fd >= 0 && f->mode != 'r' && done < f->len;) {
		long n = os_write(f->fd, f->buf + done, f->len - done);
		if (n <= 0) {
			f->len = 0;
			Val t = mk_tuple2(SM(28), mk_str("No space left on device"));
			throw(mk_exc(&e_OSError, t));
		}
		done += n;
	}
	if (f->mode != 'r')
		f->len = 0;
}
FN(file_write)
{
	File *f = file_check(a[0], 'w');
	Str *s = need_str(a[1], "write");
	if (f->fd == 1) {
		out_write(s->s, s->len);
	} else if (f->fd == 2) {
		print_error_text(s->s, s->len);
	} else {
		if (!f->buf)
			f->buf = gc_atomic(8192);
		for (size_t i = 0; i < s->len;) {
			size_t n = 8192 - f->len < s->len - i ? 8192 - f->len : s->len - i;
			mcopy(f->buf + f->len, s->s + i, n);
			f->len += n, i += n;
			if (f->len == 8192)
				file_flush(f);
		}
	}
	return mk_int(s->nch);
}
FN(file_writelines)
{
	Val it = get_iter(a[1]), x;
	while (iter_next(it, &x)) {
		Val b[2] = {a[0], x};
		file_write(2, b, NULL);
	}
	return None;
}
FN(m_file_flush) { file_flush(SELF(File)); return None; }
FN(file_close)
{
	File *f = SELF(File);
	if (f->fd >= 0) {
		file_flush(f);
		dict_del(G.files, SM((intptr_t)f));
		if (f->fd > 2)
			os_close(f->fd);
		f->fd = -1;
	}
	return None;
}
FN(file_enter) { return a[0]; }
FN(file_exit) { file_close(1, a, NULL); return False; }
FN(file_isatty) { return BOOL(SELF(File)->fd >= 0 && os_isatty(SELF(File)->fd)); }
FN(file_fileno) { return SM(SELF(File)->fd); }

Val file_new(int fd, char mode, const char *name)
{
	File *f = new_obj(&t_file, sizeof(File));
	f->fd = fd, f->mode = mode;
	f->name = AS(Str, mk_str(name));
	return (Val)f;
}

Val file_open(const char *path, char mode)
{
	int fd = os_open(path, mode);
	if (fd < 0) {
		Val a[4] = {0, SM(2), mk_str("No such file or directory"), mk_str(path)};
		a[0] = (Val)&e_FileNotFoundError;
		throw(exc_new(4, a, NULL));
	}
	Val f = file_new(fd, mode, path);
	dict_set(G.files, SM((intptr_t)f), f); // 退出时还没有关闭的文件要写回缓冲区
	return f;
}

void files_flush(void)
{
	uint32_t pos = 0;
	for (DEnt *e; dict_next(G.files, &pos, &e);)
		file_flush(AS(File, e->v));
}

static const BDef file_defs[] = {
	{"read", file_read, 1, 2, 0}, {"readline", m_file_readline, 1, 1, 0}, {"readlines", file_readlines, 1, 1, 0}, {"write", file_write, 2, 2, 0},
	{"writelines", file_writelines, 2, 2, 0}, {"flush", m_file_flush, 1, 1, 0}, {"close", file_close, 1, 1, 0}, {"__enter__", file_enter, 1, 1, 0},
	{"__exit__", file_exit, 4, 4, 0}, {"isatty", file_isatty, 1, 1, 0}, {"fileno", file_fileno, 1, 1, 0}, {"__iter__", c_iter, 1, 1, 0}, {"__next__", c_next, 1, 1, 0}, {0},
};

/* ---------------- 初始化 ---------------- */

static void add_static(Type *t, const BDef *d, Type *wrap)
{
	Wrap *w = new_obj(wrap, sizeof(Wrap));
	w->fn = mk_builtin(d);
	if (wrap == &t_classm)
		AS(Builtin, w->fn)->method = true;
	dset(t->d, d->name, (Val)w);
}

void builtin_types_init(void)
{
	type_add(&t_object, object_defs);
	type_add(&t_int, int_defs);
	type_add(&t_float, float_defs);
	type_add(&t_bool, bool_defs);
	type_add(&t_str, str_defs);
	type_add(&t_list, list_defs);
	type_add(&t_tuple, tuple_defs);
	type_add(&t_dict, dict_defs);
	type_add(&t_set, set_defs);
	type_add(&t_frozenset, frozenset_defs);
	type_add(&t_range, range_defs);
	type_add(&t_slice, slice_defs);
	type_add(&t_gen, gen_defs);
	type_add(&t_iter, iter_defs);
	type_add(&t_view, view_defs);
	type_add(&t_property, property_defs);
	type_add(&t_static, wrap_defs);
	type_add(&t_classm, wrap_defs);
	type_add(&t_super, super_defs);
	type_add(&t_type, type_defs);
	type_add(&e_BaseException, exc_defs);
	type_add(&t_file, file_defs);
	add_static(&t_str, &str_maketrans_def, &t_static);
	add_static(&t_dict, &dict_fromkeys_def, &t_classm);
}
