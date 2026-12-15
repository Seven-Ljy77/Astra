/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: 字典的"紧凑数组 + 下标表"布局与 CPython 3.6 之后的思路相同; 方法解析顺序是公开的 C3 算法。
 */
/*
	对象模型: 创建对象, 字符串与字典, 属性查找, 比较与哈希, 迭代, 下标, 转换成字符串
*/
#include "py.h"

Global G;

#define T(n) Type n;
T(t_object) T(t_type) T(t_none) T(t_bool) T(t_int) T(t_float) T(t_str) T(t_list) T(t_tuple) T(t_dict) T(t_set)
T(t_frozenset) T(t_range) T(t_slice) T(t_func) T(t_builtin) T(t_bound) T(t_module) T(t_iter) T(t_gen) T(t_property)
T(t_static) T(t_classm) T(t_super) T(t_file) T(t_cell) T(t_view) T(t_notimpl) T(t_ellipsis)
#undef T
#define X(n, b) Type e_##n;
EXC_LIST(X)
#undef X

Obj none_obj = {&t_none}, true_obj = {&t_bool}, false_obj = {&t_bool}, notimpl_obj = {&t_notimpl},
	ellipsis_obj = {&t_ellipsis};

/* ---------------- 字符串缓冲 ---------------- */

void buf_put(Buf *b, const void *s, size_t n)
{
	if (b->n + n > b->cap) {
		size_t cap = b->cap * 2 > b->n + n ? b->cap * 2 : b->n + n + 32;
		char *p = gc_atomic(cap);
		mcopy(p, b->s, b->n);
		b->s = p;
		b->cap = cap;
	}
	mcopy(b->s + b->n, s, n);
	b->n += n;
}

void buf_puts(Buf *b, const char *s) { buf_put(b, s, slen(s)); }
void buf_putc(Buf *b, char c) { buf_put(b, &c, 1); }
void buf_str(Buf *b, Val s) { buf_put(b, STR(s), AS(Str, s)->len); }
void buf_fill(Buf *b, char c, int64_t n)
{
	while (n-- > 0)
		buf_putc(b, c);
}

void buf_vfmt(Buf *b, const char *f, va_list ap)
{
	for (; *f; f++) {
		if (*f != '%') {
			const char *e = f;
			while (*e && *e != '%')
				e++;
			buf_put(b, f, e - f);
			f = e - 1;
			continue;
		}
		switch (*++f) {
		case 's': buf_puts(b, va_arg(ap, const char *)); break;
		case 'S': buf_str(b, str_of(va_arg(ap, Val))); break;
		case 'R': buf_str(b, repr_of(va_arg(ap, Val))); break;
		case 'c': buf_putc(b, (char)va_arg(ap, int)); break;
		case 'd': buf_str(b, int_str(mk_int(va_arg(ap, int)), 10)); break;
		case 'l': buf_str(b, int_str(mk_int(va_arg(ap, int64_t)), 10)); break;
		default: buf_putc(b, *f); break;
		}
	}
}

void buf_fmt(Buf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	buf_vfmt(b, fmt, ap);
	va_end(ap);
}

Val buf_val(Buf *b) { return mk_strn(b->s, b->n); }

/* ---------------- 创建对象 ---------------- */

void *new_obj(Type *t, size_t size)
{
	Obj *o = gc_alloc(size);
	o->type = t;
	return o;
}

int utf8_len(const char *s, const char *end)
{
	unsigned char c = *s;
	int n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
	return s + n <= end ? n : 1;
}

uint32_t utf8_get(const char *s, int *len)
{
	const unsigned char *p = (const unsigned char *)s;
	if (p[0] < 0x80 || p[0] < 0xc0)
		return *len = 1, p[0];
	if (p[0] < 0xe0)
		return *len = 2, (p[0] & 31u) << 6 | (p[1] & 63);
	if (p[0] < 0xf0)
		return *len = 3, (p[0] & 15u) << 12 | (p[1] & 63u) << 6 | (p[2] & 63);
	return *len = 4, (p[0] & 7u) << 18 | (p[1] & 63u) << 12 | (p[2] & 63u) << 6 | (p[3] & 63);
}

int utf8_put(char *s, uint32_t c)
{
	if (c < 0x80)
		return s[0] = c, 1;
	if (c < 0x800)
		return s[0] = 0xc0 | c >> 6, s[1] = 0x80 | (c & 63), 2;
	if (c < 0x10000)
		return s[0] = 0xe0 | c >> 12, s[1] = 0x80 | (c >> 6 & 63), s[2] = 0x80 | (c & 63), 3;
	s[0] = 0xf0 | c >> 18, s[1] = 0x80 | (c >> 12 & 63), s[2] = 0x80 | (c >> 6 & 63), s[3] = 0x80 | (c & 63);
	return 4;
}

Str *str_alloc(size_t len)
{
	if (len > 0x7fffffff)
		raise(&e_MemoryError, "string too long");
	Str *s = gc_atomic(sizeof(Str) + len + 1);
	s->o.type = &t_str;
	s->o.dict = NULL;
	s->hash = 0;
	s->len = len;
	s->interned = false;
	s->s[len] = 0;
	return s;
}

Val str_done(Str *s)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < s->len; i++)
		n += (s->s[i] & 0xc0) != 0x80;
	s->nch = n;
	return (Val)s;
}

Val mk_strn(const char *s, size_t n)
{
	Str *r = str_alloc(n);
	mcopy(r->s, s, n);
	return str_done(r);
}

Val mk_str(const char *s) { return mk_strn(s, slen(s)); }

Str *intern_str(Str *s)
{
	if (s->interned)
		return s;
	Val v = dict_get(G.interned, (Val)s);
	if (v)
		return AS(Str, v);
	if (s->o.type != &t_str)
		s = AS(Str, mk_strn(s->s, s->len));
	s->interned = true;
	dict_set(G.interned, (Val)s, (Val)s);
	return s;
}

Str *intern(const char *s) { return intern_str(AS(Str, mk_str(s))); }

/* "__getattr__"这样的名字用得非常频繁: 字符串常量的地址不变, 用地址查缓存, 不必每次计算哈希
   (驻留的字符串都在G.interned里, 不会被回收, 所以缓存不需要登记为根) */
Str *lit(const char *s)
{
	static struct { const char *s; Str *v; } cache[512];
	size_t i = ((uintptr_t)s ^ (uintptr_t)s >> 7) % 512;
	if (cache[i].s != s)
		cache[i].v = intern(s), cache[i].s = s;
	return cache[i].v;
}

uint32_t str_off(Str *s, uint32_t ch)
{
	if (s->nch == s->len)
		return ch;
	const char *p = s->s, *e = p + s->len;
	while (ch-- > 0 && p < e)
		p += utf8_len(p, e);
	return p - s->s;
}

Val mk_float(double d)
{
	Float *f = gc_atomic(sizeof(Float));
	f->o.type = &t_float;
	f->o.dict = NULL;
	f->v = d;
	return (Val)f;
}

Val mk_list(size_t n)
{
	List *l = new_obj(&t_list, sizeof(List));
	l->a = gc_alloc((n ? n : 4) * sizeof(Val));
	l->n = n;
	l->cap = n ? n : 4;
	return (Val)l;
}

void list_push(List *l, Val v)
{
	if (l->n >= l->cap) {
		size_t cap = l->cap * 2 + 4;
		Val *a = gc_alloc(cap * sizeof(Val));
		mcopy(a, l->a, l->n * sizeof(Val));
		l->a = a;
		l->cap = cap;
	}
	l->a[l->n++] = v;
}

Val mk_tuple(size_t n)
{
	Tuple *t = new_obj(&t_tuple, sizeof(Tuple) + n * sizeof(Val));
	t->n = n;
	return (Val)t;
}

Val mk_tuple2(Val a, Val b)
{
	Tuple *t = AS(Tuple, mk_tuple(2));
	t->a[0] = a;
	t->a[1] = b;
	return (Val)t;
}

Val mk_dict(void) { return (Val)new_obj(&t_dict, sizeof(Dict)); }
Val mk_set(Type *t) { return (Val)new_obj(t, sizeof(Dict)); }

Val mk_cell(Val v)
{
	Cell *c = new_obj(&t_cell, sizeof(Cell));
	c->v = v;
	return (Val)c;
}

Val mk_bound(Val fn, Val self)
{
	Bound *b = new_obj(&t_bound, sizeof(Bound));
	b->fn = fn;
	b->self = self;
	return (Val)b;
}

Val mk_builtin(const BDef *def)
{
	Builtin *b = new_obj(&t_builtin, sizeof(Builtin));
	b->def = def;
	return (Val)b;
}

Iter *mk_iter(bool (*next)(Iter *, Val *), Val a)
{
	Iter *it = new_obj(&t_iter, sizeof(Iter));
	it->next = next;
	it->a = a;
	return it;
}

Val mk_slice(Val a, Val b, Val c)
{
	Slice *s = new_obj(&t_slice, sizeof(Slice));
	s->start = a, s->stop = b, s->step = c;
	return (Val)s;
}

/* ---------------- 字典与集合 ----------------
	e是按插入顺序排列的数组, ix是开放定址的散列表, 存放 e中的下标 + 1 (0是空, DELETED是删除过)
*/

#define DELETED 0xffffffffu

static uint32_t *dict_find(Dict *d, Val k, uint64_t h, uint32_t **spare)
{
	uint32_t i = (uint32_t)(h ^ h >> 32) & d->mask;
	uint32_t *del = NULL;
	for (;; i = (i + 1) & d->mask) {
		uint32_t *p = &d->ix[i];
		if (*p == 0) {
			if (spare)
				*spare = del ? del : p;
			return NULL;
		}
		if (*p == DELETED) {
			if (!del)
				del = p;
			continue;
		}
		DEnt *e = &d->e[*p - 1];
		if (e->k == k || (e->h == h && equal(e->k, k)))
			return p;
	}
}

static void dict_resize(Dict *d, uint32_t want)
{
	uint32_t size = 8;
	while (size < want * 2)
		size *= 2;
	uint32_t *ix = gc_atomic(size * 4);
	mzero(ix, size * 4);
	uint32_t cap = size * 2 / 3;
	DEnt *e = gc_alloc(cap * sizeof(DEnt));
	uint32_t n = 0;
	for (uint32_t i = 0; i < d->used; i++) {
		if (!d->e[i].k)
			continue;
		e[n] = d->e[i];
		uint32_t j = (uint32_t)(e[n].h ^ e[n].h >> 32) & (size - 1);
		while (ix[j])
			j = (j + 1) & (size - 1);
		ix[j] = ++n;
	}
	d->e = e, d->ix = ix, d->ecap = cap, d->mask = size - 1, d->used = d->live = n;
}

Val dict_get(Dict *d, Val k)
{
	if (d->live == 0)
		return 0;
	uint32_t *p = dict_find(d, k, hash(k), NULL);
	return p ? d->e[*p - 1].v : 0;
}

void dict_set(Dict *d, Val k, Val v)
{
	uint64_t h = hash(k);
	uint32_t *spare;
	if (!d->ix)
		dict_resize(d, 4);
	uint32_t *p = dict_find(d, k, h, &spare);
	if (p) {
		d->e[*p - 1].v = v;
		return;
	}
	if (d->used >= d->ecap) {
		dict_resize(d, d->live + 1 + d->live / 2);
		dict_find(d, k, h, &spare);
	}
	d->e[d->used] = (DEnt){k, v, h};
	*spare = ++d->used;
	d->live++;
}

bool dict_del(Dict *d, Val k)
{
	if (d->live == 0)
		return false;
	uint32_t *p = dict_find(d, k, hash(k), NULL);
	if (!p)
		return false;
	uint32_t i = *p - 1;
	d->e[i].k = d->e[i].v = 0;
	*p = DELETED;
	d->live--;
	if (i + 1 == d->used) // 从末尾删除 (popitem): 立刻收回位置
		while (d->used > 0 && !d->e[d->used - 1].k)
			d->used--;
	return true;
}

void dict_clear(Dict *d)
{
	d->e = NULL, d->ix = NULL;
	d->used = d->live = d->ecap = d->mask = 0;
}

Dict *dict_copy(Dict *d, Type *t)
{
	Dict *r = new_obj(t, sizeof(Dict));
	if (d->live) {
		r->e = d->e, r->used = d->used;
		dict_resize(r, d->live);
	}
	return r;
}

bool dict_next(Dict *d, uint32_t *pos, DEnt **e)
{
	for (; *pos < d->used; ++*pos)
		if (d->e[*pos].k) {
			*e = &d->e[(*pos)++];
			return true;
		}
	return false;
}

/* 把映射、或者键值对的序列合并进来 */
void dict_update(Dict *d, Val src)
{
	uint32_t pos = 0;
	DEnt *e;
	if (IS(src, K_DICT)) {
		while (dict_next(AS(Dict, src), &pos, &e))
			dict_set(d, e->k, e->v);
		return;
	}
	Val it, x, keys = get_attr_opt(src, lit("keys"));
	if (keys) {
		it = get_iter(call0(keys));
		while (iter_next(it, &x))
			dict_set(d, x, get_item(src, x));
		return;
	}
	it = get_iter(src);
	for (int i = 0; iter_next(it, &x); i++) {
		List *p = AS(List, to_list(x));
		if (p->n != 2)
			raise(&e_ValueError, "dictionary update sequence element #%d has length %d; 2 is required", i, (int)p->n);
		dict_set(d, p->a[0], p->a[1]);
	}
}

Val dget(Dict *d, const char *name) { return dict_get(d, (Val)intern(name)); }
void dset(Dict *d, const char *name, Val v) { dict_set(d, (Val)intern(name), v); }

/* ---------------- 哈希、真值、比较 ---------------- */

uint64_t hash(Val v)
{
	if (IS_SM(v))
		return int_hash(v);
	if (TYPE(v)->user) {
		Val f = type_lookup(TYPE(v), lit("__hash__"));
		if (f == None)
			raise(&e_TypeError, "unhashable type: '%s'", type_name(v));
		if (f && !IS(f, K_BUILTIN)) {
			Val r = call1(f, v);
			if (!IS(r, K_INT))
				raise(&e_TypeError, "__hash__ method should return an integer");
			return int_hash(r);
		}
	}
	return hash_native(v);
}

uint64_t hash_native(Val v)
{
	if (IS_SM(v))
		return int_hash(v);
	switch (KIND(v)) {
	case K_STR: {
		Str *s = AS(Str, v);
		if (!s->hash) {
			uint64_t h = 0xcbf29ce484222325ull; // FNV-1a
			for (uint32_t i = 0; i < s->len; i++)
				h = (h ^ (unsigned char)s->s[i]) * 0x100000001b3ull;
			s->hash = h ? h : 1;
		}
		return s->hash;
	}
	case K_BOOL:
	case K_INT: return int_hash(v);
	case K_FLOAT: {
		double d = AS(Float, v)->v;
		if (f_trunc(d) == d && !is_inf(d))
			return int_hash(int_from_double(d));
		if (is_nan(d) || is_inf(d))
			return is_nan(d) ? 0 : d > 0 ? 314159 : (uint64_t)-314159;
		/* 按有理数 m*2^e 模 2^61-1 计算, 所以与相等的整数哈希相同 */
		const uint64_t P = (1ull << 61) - 1;
		int e;
		double m = f_frexp(f_fabs(d), &e);
		uint64_t h = 0;
		while (m != 0) {
			h = (h << 28 & P) | h >> 33;
			m *= 268435456.0;
			e -= 28;
			uint64_t y = (uint64_t)m;
			m -= (double)y;
			h += y;
			if (h >= P)
				h -= P;
		}
		e = e >= 0 ? e % 61 : 60 - (-1 - e) % 61;
		h = (h << e & P) | h >> (61 - e);
		h = d < 0 ? -h : h;
		return h == (uint64_t)-1 ? (uint64_t)-2 : h;
	}
	case K_TUPLE: {
		uint64_t h = 0x345678;
		for (size_t i = 0; i < AS(Tuple, v)->n; i++)
			h = (h ^ hash(AS(Tuple, v)->a[i])) * 0x9e3779b97f4a7c15ull, h ^= h >> 31;
		return h;
	}
	case K_LIST: case K_DICT: goto bad;
	case K_SET: {
		if (is_subtype(TYPE(v), &t_set))
			goto bad;
		uint64_t h = 1927868237;
		uint32_t pos = 0;
		for (DEnt *e; dict_next(AS(Dict, v), &pos, &e);)
			h ^= (e->h ^ e->h << 16 ^ 89869747) * 3644798167u;
		return h;
	}
	case K_BOUND: return hash(AS(Bound, v)->self) * 31 + hash(AS(Bound, v)->fn);
	default: break;
	}
	return v >> 4 ^ v >> 20;
bad:
	raise(&e_TypeError, "unhashable type: '%s'", type_name(v));
}

bool is_true(Val v)
{
	if (IS_SM(v))
		return SMV(v) != 0;
	if (v == True)
		return true;
	if (v == False || v == None)
		return false;
	if (TYPE(v)->user) {
		Val f = find_special(v, "__bool__");
		if (f)
			return call0(f) == True;
		f = find_special(v, "__len__");
		if (f)
			return call0(f) != SM(0);
	}
	switch (KIND(v)) {
	case K_FLOAT: return AS(Float, v)->v != 0;
	case K_STR: return AS(Str, v)->len != 0;
	case K_LIST: case K_TUPLE: case K_DICT: case K_SET: case K_RANGE: case K_VIEW: return length(v) != 0;
	default: return true;
	}
}

static bool is_num(Val v) { Kind k = KIND(v); return k == K_INT || k == K_BOOL || k == K_FLOAT; }

/* 比较两个数; 有nan时返回2 */
static int num_cmp(Val a, Val b)
{
	bool fa = IS(a, K_FLOAT), fb = IS(b, K_FLOAT);
	if (!fa && !fb)
		return int_cmp(a, b);
	if (fa && fb) {
		double x = AS(Float, a)->v, y = AS(Float, b)->v;
		return x < y ? -1 : x > y ? 1 : x == y ? 0 : 2;
	}
	if (fa)
		return float_cmp_int(AS(Float, a)->v, b);
	int c = float_cmp_int(AS(Float, b)->v, a);
	return c == 2 ? 2 : -c;
}

int str_cmp(Str *a, Str *b)
{
	uint32_t n = a->len < b->len ? a->len : b->len;
	int c = mcmp(a->s, b->s, n); // UTF-8按字节比较的顺序与按字符编号比较相同
	return c ? c : (a->len > b->len) - (a->len < b->len);
}

static const char *const cmp_names[] = {"__lt__", "__le__", "__eq__", "__ne__", "__gt__", "__ge__"};
static const char *const cmp_signs[] = {"<", "<=", "==", "!=", ">", ">="};
static const int cmp_swap[] = {C_GT, C_GE, C_EQ, C_NE, C_LT, C_LE};

/* 用户定义的比较方法; 没有或者返回NotImplemented时返回0 */
static Val user_cmp(int op, Val a, Val b)
{
	for (int i = 0; i < 2; i++) {
		if (TYPE(a)->user) {
			Val f = find_special(a, cmp_names[op]), r;
			if (f && (r = call1(f, b)) != NotImpl)
				return r;
			if (op == C_NE && !f && (f = find_special(a, "__eq__")) && (r = call1(f, b)) != NotImpl)
				return BOOL(!is_true(r));
		}
		Val t = a;
		a = b, b = t, op = cmp_swap[op];
	}
	return 0;
}

static Dict *as_set(Val v);

bool equal(Val a, Val b)
{
	if (a == b)
		return !IS(a, K_FLOAT) || AS(Float, a)->v == AS(Float, a)->v;
	if (IS_SM(a) && IS_SM(b))
		return false;
	if (TYPE(a)->user || TYPE(b)->user) {
		Val r = user_cmp(C_EQ, a, b);
		if (r)
			return is_true(r);
	}
	return equal_native(a, b);
}

bool equal_native(Val a, Val b)
{
	Kind ka = KIND(a), kb = KIND(b);
	if (ka == K_STR && kb == K_STR)
		return AS(Str, a)->len == AS(Str, b)->len && mcmp(STR(a), STR(b), AS(Str, a)->len) == 0;
	if (is_num(a) && is_num(b))
		return num_cmp(a, b) == 0;
	if (ka != kb)
		return false;
	switch (ka) {
	case K_LIST: case K_TUPLE: {
		stack_check();
		size_t n = length(a);
		if (n != length(b))
			return false;
		for (size_t i = 0; i < n; i++) {
			Val x = ka == K_LIST ? AS(List, a)->a[i] : AS(Tuple, a)->a[i];
			Val y = ka == K_LIST ? AS(List, b)->a[i] : AS(Tuple, b)->a[i];
			if (x != y && !equal(x, y))
				return false;
		}
		return true;
	}
	case K_DICT: case K_SET: {
		Dict *x = AS(Dict, a), *y = AS(Dict, b);
		if (x->live != y->live)
			return false;
		uint32_t pos = 0;
		for (DEnt *e; dict_next(x, &pos, &e);) {
			Val v = dict_get(y, e->k);
			if (!v || (ka == K_DICT && v != e->v && !equal(v, e->v)))
				return false;
		}
		return true;
	}
	case K_RANGE: return equal(to_list(a), to_list(b));
	case K_BOUND: return AS(Bound, a)->self == AS(Bound, b)->self && AS(Bound, a)->fn == AS(Bound, b)->fn;
	case K_SLICE: {
		Slice *x = AS(Slice, a), *y = AS(Slice, b);
		return equal(x->start, y->start) && equal(x->stop, y->stop) && equal(x->step, y->step);
	}
	case K_VIEW:
		if (AS(View, a)->what != AS(View, b)->what || AS(View, a)->what == 1)
			return false;
		if (AS(View, a)->what == 2)
			return equal((Val)AS(View, a)->d, (Val)AS(View, b)->d);
		return equal((Val)as_set(a), (Val)as_set(b));
	default: return false;
	}
}

bool less(Val a, Val b)
{
	if (IS_SM(a) && IS_SM(b))
		return (int64_t)a < (int64_t)b;
	if (TYPE(a) == &t_str && TYPE(b) == &t_str)
		return str_cmp(AS(Str, a), AS(Str, b)) < 0;
	return is_true(compare(C_LT, a, b));
}

static bool subset(Dict *a, Dict *b)
{
	uint32_t pos = 0;
	for (DEnt *e; dict_next(a, &pos, &e);)
		if (!dict_get(b, e->k))
			return false;
	return true;
}

static Dict *as_set(Val v)
{
	if (IS(v, K_SET))
		return AS(Dict, v);
	if (IS(v, K_VIEW)) {
		Dict *s = AS(Dict, mk_set(&t_set));
		Val it = get_iter(v), x;
		while (iter_next(it, &x))
			dict_set(s, x, None);
		return s;
	}
	return NULL;
}

Val compare(int op, Val a, Val b)
{
	switch (op) {
	case C_IN: return BOOL(contains(b, a));
	case C_NOTIN: return BOOL(!contains(b, a));
	case C_IS: return BOOL(a == b);
	case C_ISNOT: return BOOL(a != b);
	}
	int c;
	if (IS_SM(a) && IS_SM(b)) {
		c = ((int64_t)a > (int64_t)b) - ((int64_t)a < (int64_t)b);
		goto done;
	}
	if (TYPE(a)->user || TYPE(b)->user) {
		Val r = user_cmp(op, a, b);
		if (r)
			return r;
	}
	if (op == C_EQ)
		return BOOL(equal(a, b));
	if (op == C_NE)
		return BOOL(!equal(a, b));
	if (is_num(a) && is_num(b)) {
		c = num_cmp(a, b);
		if (c == 2)
			return False;
		goto done;
	}
	Kind ka = KIND(a), kb = KIND(b);
	if (ka == K_STR && kb == K_STR) {
		c = str_cmp(AS(Str, a), AS(Str, b));
		goto done;
	}
	if (ka == kb && (ka == K_LIST || ka == K_TUPLE)) {
		stack_check();
		size_t na = length(a), nb = length(b);
		for (size_t i = 0; i < na && i < nb; i++) {
			Val x = ka == K_LIST ? AS(List, a)->a[i] : AS(Tuple, a)->a[i];
			Val y = ka == K_LIST ? AS(List, b)->a[i] : AS(Tuple, b)->a[i];
			if (!equal(x, y))
				return compare(op, x, y);
		}
		c = (na > nb) - (na < nb);
		goto done;
	}
	Dict *x = as_set(a), *y = as_set(b);
	if (x && y) {
		switch (op) {
		case C_LE: return BOOL(subset(x, y));
		case C_LT: return BOOL(x->live < y->live && subset(x, y));
		case C_GE: return BOOL(subset(y, x));
		default: return BOOL(y->live < x->live && subset(y, x));
		}
	}
	raise(&e_TypeError, "'%s' not supported between instances of '%s' and '%s'", cmp_signs[op], type_name(a), type_name(b));
done:
	switch (op) {
	case C_LT: return BOOL(c < 0);
	case C_LE: return BOOL(c <= 0);
	case C_EQ: return BOOL(c == 0);
	case C_NE: return BOOL(c != 0);
	case C_GT: return BOOL(c > 0);
	default: return BOOL(c >= 0);
	}
}

static int64_t str_index(Str *s, Str *sub)
{
	for (uint32_t i = 0; i + sub->len <= s->len; i++)
		if (mcmp(s->s + i, sub->s, sub->len) == 0)
			return i;
	return -1;
}

bool contains_native(Val c, Val x);

bool contains(Val c, Val x)
{
	if (TYPE(c)->user) {
		Val f = find_special(c, "__contains__");
		if (f)
			return is_true(call1(f, x));
	}
	return contains_native(c, x);
}

bool contains_native(Val c, Val x)
{
	switch (KIND(c)) {
	case K_DICT: case K_SET: return dict_get(AS(Dict, c), x) != 0;
	case K_STR:
		if (!IS(x, K_STR))
			raise(&e_TypeError, "'in <string>' requires string as left operand, not %s", type_name(x));
		return str_index(AS(Str, c), AS(Str, x)) >= 0;
	case K_RANGE:
		if (IS(x, K_INT)) {
			Range *r = AS(Range, c);
			Val q, m;
			bool up = int_sign(r->step) > 0;
			if (up ? (int_cmp(x, r->start) < 0 || int_cmp(x, r->stop) >= 0) : (int_cmp(x, r->start) > 0 || int_cmp(x, r->stop) <= 0))
				return false;
			int_divmod(int_sub(x, r->start), r->step, &q, &m);
			return m == SM(0);
		}
		break;
	case K_VIEW:
		if (AS(View, c)->what == 0)
			return dict_get(AS(View, c)->d, x) != 0;
		break;
	default: break;
	}
	Val it = get_iter(c), y;
	while (iter_next(it, &y))
		if (y == x || equal(y, x))
			return true;
	return false;
}

/* ---------------- 类型 ---------------- */

static struct { Type *t; Str *name; Val v; } type_cache[1024]; // 方法查找的缓存; 任何类有变化时整个清空
static void cache_clear(void) { mzero(type_cache, sizeof(type_cache)); }

static Val tuple1(Val v)
{
	Val t = mk_tuple(1);
	AS(Tuple, t)->a[0] = v;
	return t;
}

/* 方法解析顺序: C3线性化 —— 自己, 然后合并各个父类的顺序与父类列表 */
static Val c3_mro(Type *t)
{
	Tuple *bases = AS(Tuple, t->bases);
	size_t k = bases->n;
	Val seqs = mk_list(0), out = mk_list(0);
	list_push(AS(List, out), (Val)t);
	for (size_t i = 0; i < k; i++)
		list_push(AS(List, seqs), to_list(AS(Type, bases->a[i])->mro));
	list_push(AS(List, seqs), to_list(t->bases));
	List *ss = AS(List, seqs);
	for (;;) {
		Val pick = 0;
		bool any = false;
		for (size_t i = 0; i < ss->n && !pick; i++) {
			List *s = AS(List, ss->a[i]);
			if (s->n == 0)
				continue;
			any = true;
			pick = s->a[0]; // 不能出现在其他序列的后面部分
			for (size_t j = 0; j < ss->n && pick; j++) {
				List *u = AS(List, ss->a[j]);
				for (size_t m = 1; m < u->n; m++)
					if (u->a[m] == s->a[0])
						pick = 0;
			}
		}
		if (!any)
			return to_tuple(out);
		if (!pick)
			raise(&e_TypeError, "Cannot create a consistent method resolution order (MRO) for bases");
		list_push(AS(List, out), pick);
		for (size_t i = 0; i < ss->n; i++) {
			List *s = AS(List, ss->a[i]);
			if (s->n && s->a[0] == pick) {
				mcopy(s->a, s->a + 1, (s->n - 1) * sizeof(Val));
				s->n--;
			}
		}
	}
}

void type_init(Type *t, const char *name, Kind k, Type *base)
{
	gc_root(t, sizeof(*t));
	t->o.type = &t_type;
	t->name = AS(Str, mk_str(name));
	t->kind = k;
	t->d = AS(Dict, mk_dict());
	t->bases = base ? tuple1((Val)base) : mk_tuple(0);
	t->mro = c3_mro(t);
}

void type_add(Type *t, const BDef *d)
{
	for (; d->name; d++) {
		Val b = mk_builtin(d);
		AS(Builtin, b)->method = true;
		dset(t->d, d->name, b);
	}
}

Type *mk_type(Str *name, Val bases, Dict *d)
{
	Type *t = new_obj(&t_type, sizeof(Type));
	if (AS(Tuple, bases)->n == 0)
		bases = tuple1((Val)&t_object);
	t->name = name;
	t->user = true;
	t->bases = bases;
	t->d = d;
	t->kind = K_OBJECT;
	for (size_t i = 0; i < AS(Tuple, bases)->n; i++) {
		Val b = AS(Tuple, bases)->a[i];
		if (!IS(b, K_TYPE))
			raise(&e_TypeError, "bases must be types");
		Kind k = AS(Type, b)->kind;
		if (k == K_BOOL || k == K_NONE || k == K_FUNC || k == K_RANGE || k == K_SLICE || k == K_GEN)
			raise(&e_TypeError, "type '%s' is not an acceptable base type", AS(Type, b)->name->s);
		if (k != K_OBJECT)
			t->kind = k;
	}
	t->mro = c3_mro(t);
	if (dget(d, "__eq__") && !dget(d, "__hash__"))
		dset(d, "__hash__", None);
	cache_clear();
	return t;
}

bool is_subtype(Type *a, Type *b)
{
	if (a == b)
		return true;
	Tuple *m = AS(Tuple, a->mro);
	for (size_t i = 0; i < m->n; i++)
		if (m->a[i] == (Val)b)
			return true;
	return false;
}

bool is_instance(Val v, Val cls)
{
	if (IS(cls, K_TUPLE)) {
		for (size_t i = 0; i < AS(Tuple, cls)->n; i++)
			if (is_instance(v, AS(Tuple, cls)->a[i]))
				return true;
		return false;
	}
	if (!IS(cls, K_TYPE))
		raise(&e_TypeError, "isinstance() arg 2 must be a type or a tuple of types");
	return is_subtype(TYPE(v), AS(Type, cls));
}

const char *type_name(Val v) { return TYPE(v)->name->s; }

static Val lookup_from(Tuple *mro, size_t i, Str *name)
{
	for (; i < mro->n; i++) {
		Val v = dict_get(AS(Type, mro->a[i])->d, (Val)name);
		if (v)
			return v;
	}
	return 0;
}

Val type_lookup(Type *t, Str *name)
{
	size_t i = ((uintptr_t)t >> 4 ^ (uintptr_t)name >> 4) % 1024;
	if (type_cache[i].t == t && type_cache[i].name == name)
		return type_cache[i].v;
	Val v = lookup_from(AS(Tuple, t->mro), 0, name);
	type_cache[i].t = t, type_cache[i].name = name, type_cache[i].v = v;
	return v;
}

/* 从类中取出的属性绑定到对象上 */
static Val bind(Val x, Val self, Type *t)
{
	if (IS_SM(x))
		return x;
	switch (KIND(x)) {
	case K_FUNC: return self ? mk_bound(x, self) : x;
	case K_BUILTIN: return self && AS(Builtin, x)->method ? mk_bound(x, self) : x;
	case K_STATIC: return AS(Wrap, x)->fn;
	case K_CLASSM: return mk_bound(AS(Wrap, x)->fn, (Val)t);
	case K_PROPERTY:
		if (!self)
			return x;
		if (AS(Property, x)->get == None)
			raise(&e_AttributeError, "unreadable attribute");
		return call1(AS(Property, x)->get, self);
	default:
		if (TYPE(x)->user) {
			Val g = type_lookup(TYPE(x), lit("__get__"));
			if (g) {
				Val a[3] = {x, self ? self : None, (Val)t};
				return call(g, 3, a, NULL);
			}
		}
		return x;
	}
}

Val find_special(Val v, const char *name)
{
	Type *t = TYPE(v);
	if (!t->user)
		return 0;
	Val x = type_lookup(t, lit(name));
	if (!x || (IS(x, K_BUILTIN) && AS(Builtin, x)->method)) // 继承自内置类型的方法由C代码处理
		return 0;
	return bind(x, v, t);
}

/* 少数由C结构体字段提供的属性 */
static Val field(Val v, Str *name)
{
	const char *n = name->s;
	if (seq(n, "__class__"))
		return (Val)TYPE(v);
	switch (KIND(v)) {
	case K_TYPE: {
		Type *t = AS(Type, v);
		if (seq(n, "__name__") || seq(n, "__qualname__")) return (Val)t->name;
		if (seq(n, "__mro__")) return t->mro;
		if (seq(n, "__bases__")) return t->bases;
		if (seq(n, "__dict__")) return (Val)t->d;
		if (seq(n, "__doc__")) return None;
		if (seq(n, "__module__")) return mk_str("builtins");
		break;
	}
	case K_FUNC: {
		Func *f = AS(Func, v);
		if (seq(n, "__name__")) return (Val)f->name;
		if (seq(n, "__qualname__")) return (Val)f->qual;
		if (seq(n, "__doc__")) return f->doc;
		if (seq(n, "__defaults__")) return f->defaults ? f->defaults : None;
		if (seq(n, "__module__")) return mk_str("__main__");
		if (seq(n, "__dict__")) return (Val)(f->o.dict ? f->o.dict : (f->o.dict = AS(Dict, mk_dict())));
		break;
	}
	case K_BUILTIN:
		if (seq(n, "__name__") || seq(n, "__qualname__")) return mk_str(AS(Builtin, v)->def->name);
		if (seq(n, "__doc__")) return None;
		break;
	case K_BOUND:
		if (seq(n, "__self__")) return AS(Bound, v)->self;
		if (seq(n, "__func__")) return AS(Bound, v)->fn;
		return get_attr_opt(AS(Bound, v)->fn, name);
	case K_MODULE:
		if (seq(n, "__name__")) return (Val)AS(Module, v)->name;
		if (seq(n, "__dict__")) return (Val)v;
		break;
	case K_EXC: {
		Exc *e = AS(Exc, v);
		if (seq(n, "args")) return e->args;
		if (seq(n, "__cause__")) return e->cause ? e->cause : None;
		if (seq(n, "__context__")) return e->context ? e->context : None;
		if (seq(n, "__traceback__")) return None;
		if (seq(n, "value") && exc_is(v, &e_StopIteration)) return AS(Tuple, e->args)->n ? AS(Tuple, e->args)->a[0] : None;
		if (seq(n, "code") && exc_is(v, &e_SystemExit)) return AS(Tuple, e->args)->n ? AS(Tuple, e->args)->a[0] : None;
		if (seq(n, "msg") && exc_is(v, &e_SyntaxError)) return AS(Tuple, e->args)->n ? AS(Tuple, e->args)->a[0] : None;
		break;
	}
	case K_SLICE:
		if (seq(n, "start")) return AS(Slice, v)->start;
		if (seq(n, "stop")) return AS(Slice, v)->stop;
		if (seq(n, "step")) return AS(Slice, v)->step;
		break;
	case K_RANGE:
		if (seq(n, "start")) return AS(Range, v)->start;
		if (seq(n, "stop")) return AS(Range, v)->stop;
		if (seq(n, "step")) return AS(Range, v)->step;
		break;
	case K_PROPERTY:
		if (seq(n, "fget")) return AS(Property, v)->get;
		if (seq(n, "fset")) return AS(Property, v)->set;
		break;
	case K_FILE:
		if (seq(n, "name")) return (Val)AS(File, v)->name;
		if (seq(n, "closed")) return BOOL(AS(File, v)->fd < 0);
		if (seq(n, "mode")) return mk_strn(&AS(File, v)->mode, 1);
		break;
	case K_INT: case K_BOOL:
		if (seq(n, "real") || seq(n, "numerator")) return v;
		if (seq(n, "imag")) return SM(0);
		if (seq(n, "denominator")) return SM(1);
		break;
	default: break;
	}
	if (seq(n, "__dict__") && TYPE(v)->user) {
		Obj *o = AS(Obj, v);
		return (Val)(o->dict ? o->dict : (o->dict = AS(Dict, mk_dict())));
	}
	if (seq(n, "__doc__"))
		return None;
	return 0;
}

Val get_attr_opt(Val v, Str *name)
{
	Type *t = TYPE(v);
	if (t->user) {
		Val f = type_lookup(t, lit("__getattribute__"));
		if (f && !IS(f, K_BUILTIN)) {
			Val a[2] = {v, (Val)name};
			return call(f, 2, a, NULL);
		}
	}
	if (t->kind == K_TYPE) {
		Val x = type_lookup(AS(Type, v), name);
		if (x) {
			if (IS(x, K_CLASSM))
				return mk_bound(AS(Wrap, x)->fn, v);
			return bind(x, 0, AS(Type, v));
		}
	} else if (t->kind == K_SUPER) {
		Super *s = AS(Super, v);
		bool on_type = IS(s->self, K_TYPE) && is_subtype(AS(Type, s->self), s->cls);
		Type *st = on_type ? AS(Type, s->self) : TYPE(s->self);
		Tuple *m = AS(Tuple, st->mro);
		size_t i = 0;
		while (i < m->n && m->a[i] != (Val)s->cls)
			i++;
		Val x = lookup_from(m, i + 1, name);
		return x ? bind(x, on_type && !IS(x, K_CLASSM) ? 0 : s->self, st) : 0;
	}
	Val x = type_lookup(t, name);
	if (x && !IS_SM(x) && KIND(x) == K_PROPERTY)
		return bind(x, v, t);
	if (!IS_SM(v) && AS(Obj, v)->dict) {
		Val y = dict_get(AS(Obj, v)->dict, (Val)name);
		if (y)
			return y;
	}
	if (x)
		return bind(x, v, t);
	x = field(v, name);
	if (x)
		return x;
	if (t->user) {
		Val f = find_special(v, "__getattr__");
		if (f)
			return call1(f, (Val)name);
	}
	return 0;
}

Val get_attr(Val v, Str *name)
{
	Val x = get_attr_opt(v, name);
	if (x)
		return x;
	if (IS(v, K_TYPE))
		raise(&e_AttributeError, "type object '%s' has no attribute '%s'", AS(Type, v)->name->s, name->s);
	if (IS(v, K_MODULE))
		raise(&e_AttributeError, "module '%s' has no attribute '%s'", AS(Module, v)->name->s, name->s);
	raise(&e_AttributeError, "'%s' object has no attribute '%s'", IS(v, K_SUPER) ? "super" : type_name(v), name->s);
}

bool get_method(Val v, Str *name, Val *fn, Val *self)
{
	Type *t = TYPE(v);
	if (t->kind != K_TYPE && t->kind != K_SUPER) {
		Val x = type_lookup(t, name);
		if (x && !IS_SM(x) && (KIND(x) == K_FUNC || (KIND(x) == K_BUILTIN && AS(Builtin, x)->method))) {
			if (IS_SM(v) || !AS(Obj, v)->dict || !dict_get(AS(Obj, v)->dict, (Val)name)) {
				*fn = x, *self = v;
				return true;
			}
		}
	}
	*fn = get_attr(v, name), *self = 0;
	return false;
}

void set_attr(Val v, Str *name, Val x)
{
	Type *t = TYPE(v);
	if (t->user) {
		Val f = find_special(v, x ? "__setattr__" : "__delattr__");
		if (f) {
			Val a[2] = {(Val)name, x};
			call(f, x ? 2 : 1, a, NULL);
			return;
		}
	}
	Val p = type_lookup(t, name);
	if (p && !IS_SM(p) && t->kind != K_TYPE) {
		if (KIND(p) == K_PROPERTY) {
			Val f = x ? AS(Property, p)->set : AS(Property, p)->del;
			if (f == None)
				raise(&e_AttributeError, x ? "can't set attribute '%s'" : "can't delete attribute '%s'", name->s);
			Val a[2] = {v, x};
			call(f, x ? 2 : 1, a, NULL);
			return;
		}
		Val f;
		if (x && TYPE(p)->user && (f = find_special(p, "__set__"))) {
			Val a[2] = {v, x};
			call(f, 2, a, NULL);
			return;
		}
	}
	Dict **d;
	if (t->kind == K_TYPE) {
		if (!AS(Type, v)->user)
			raise(&e_TypeError, "cannot set '%s' attribute of immutable type '%s'", name->s, AS(Type, v)->name->s);
		d = &AS(Type, v)->d;
		cache_clear();
	} else if (t->user || t->kind == K_FUNC || t->kind == K_MODULE || t->kind == K_EXC) {
		d = &AS(Obj, v)->dict;
		if (t->kind == K_FUNC && x) {
			if (seq(name->s, "__name__")) { AS(Func, v)->name = AS(Str, x); return; }
			if (seq(name->s, "__qualname__")) { AS(Func, v)->qual = AS(Str, x); return; }
			if (seq(name->s, "__doc__")) { AS(Func, v)->doc = x; return; }
		}
		if (t->kind == K_EXC && x && seq(name->s, "args")) { AS(Exc, v)->args = to_tuple(x); return; }
		if (t->user && x && seq(name->s, "__class__")) { AS(Obj, v)->type = AS(Type, x); return; }
	} else {
		raise(&e_AttributeError, "'%s' object has no attribute '%s'", type_name(v), name->s);
	}
	if (x) {
		if (!*d)
			*d = AS(Dict, mk_dict());
		dict_set(*d, (Val)name, x);
	} else if (!*d || !dict_del(*d, (Val)name)) {
		raise(&e_AttributeError, "%s", name->s);
	}
}

static void add_keys(Dict *out, Dict *d)
{
	uint32_t pos = 0;
	if (d)
		for (DEnt *e; dict_next(d, &pos, &e);)
			dict_set(out, e->k, None);
}

Val dir_of(Val v)
{
	Dict *s = AS(Dict, mk_set(&t_set));
	if (!IS_SM(v) && !IS(v, K_TYPE))
		add_keys(s, AS(Obj, v)->dict);
	if (!IS(v, K_MODULE)) {
		Tuple *m = AS(Tuple, IS(v, K_TYPE) ? AS(Type, v)->mro : TYPE(v)->mro);
		for (size_t i = 0; i < m->n; i++)
			add_keys(s, AS(Type, m->a[i])->d);
	}
	return to_list((Val)s);
}

/* ---------------- 迭代 ---------------- */

static bool next_list(Iter *it, Val *v)
{
	List *l = AS(List, it->a);
	if (it->i < 0 || (size_t)it->i >= l->n) {
		it->i = -1; // 一旦结束, 之后再追加元素也不恢复
		return false;
	}
	*v = l->a[it->i++];
	return true;
}

static bool next_tuple(Iter *it, Val *v)
{
	Tuple *l = AS(Tuple, it->a);
	if ((size_t)it->i >= l->n)
		return false;
	*v = l->a[it->i++];
	return true;
}

static bool next_str(Iter *it, Val *v)
{
	Str *s = AS(Str, it->a);
	if (it->i >= s->len)
		return false;
	int n = utf8_len(s->s + it->i, s->s + s->len);
	*v = mk_strn(s->s + it->i, n);
	it->i += n;
	return true;
}

static bool next_dict(Iter *it, Val *v) // b: 0 键, 1 值, 2 键值对
{
	Dict *d = AS(Dict, it->a);
	if (d->live != it->n)
		raise(&e_RuntimeError, "%s changed size during iteration", TYPE(it->a)->kind == K_SET ? "Set" : "dictionary");
	uint32_t pos = (uint32_t)it->i;
	DEnt *e;
	if (!dict_next(d, &pos, &e))
		return false;
	it->i = pos;
	*v = it->b == 0 ? e->k : it->b == 1 ? e->v : mk_tuple2(e->k, e->v);
	return true;
}

static bool next_range(Iter *it, Val *v) // i: 当前值, n: 剩余个数, b: 步长
{
	if (it->n <= 0)
		return false;
	it->n--;
	*v = mk_int(it->i);
	it->i += SMV(it->b);
	return true;
}

static bool next_range_big(Iter *it, Val *v)
{
	Range *r = AS(Range, it->a);
	if (int_cmp(it->b, r->len) >= 0)
		return false;
	*v = int_add(r->start, int_mul(it->b, r->step));
	it->b = int_add(it->b, SM(1));
	return true;
}

struct item_arg { Val v, i; };
static Val do_item(void *p) { struct item_arg *a = p; return get_item(a->v, a->i); }

static bool next_seq(Iter *it, Val *v) // 只定义了__getitem__的类
{
	struct item_arg a = {it->a, mk_int(it->i++)};
	if (protect(do_item, &a, v))
		return true;
	if (exc_is(*v, &e_IndexError) || exc_is(*v, &e_StopIteration))
		return false;
	throw(*v);
}

Val get_iter_native(Val v);

Val get_iter(Val v)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, "__iter__");
		if (f)
			return call0(f);
		if (KIND(v) == K_OBJECT && find_special(v, "__getitem__"))
			return (Val)mk_iter(next_seq, v);
	}
	return get_iter_native(v);
}

Val get_iter_native(Val v)
{
	Iter *it;
	switch (KIND(v)) {
	case K_LIST: return (Val)mk_iter(next_list, v);
	case K_TUPLE: return (Val)mk_iter(next_tuple, v);
	case K_STR: return (Val)mk_iter(next_str, v);
	case K_DICT: case K_SET:
		it = mk_iter(next_dict, v);
		it->n = AS(Dict, v)->live;
		return (Val)it;
	case K_VIEW:
		it = mk_iter(next_dict, (Val)AS(View, v)->d);
		it->n = AS(View, v)->d->live;
		it->b = AS(View, v)->what;
		return (Val)it;
	case K_RANGE: {
		Range *r = AS(Range, v);
		int64_t a, b;
		if (!int_fits(r->start, &a) || !int_fits(r->stop, &b) || !IS_SM(r->len) || !IS_SM(r->step) ||
			!IS_SM(r->start) || !IS_SM(r->stop)) {
			it = mk_iter(next_range_big, v);
			it->b = SM(0);
			return (Val)it;
		}
		it = mk_iter(next_range, v);
		it->i = a;
		it->n = SMV(r->len);
		it->b = r->step;
		return (Val)it;
	}
	case K_ITER: case K_GEN: case K_FILE: return v;
	default: break;
	}
	raise(&e_TypeError, "'%s' object is not iterable", type_name(v));
}

static Val do_next(void *p)
{
	Val f = find_special(*(Val *)p, "__next__");
	if (!f)
		raise(&e_TypeError, "'%s' object is not an iterator", type_name(*(Val *)p));
	return call0(f);
}

bool iter_next(Val it, Val *out)
{
	switch (KIND(it)) {
	case K_ITER: return AS(Iter, it)->next(AS(Iter, it), out);
	case K_GEN: return gen_resume(AS(Gen, it), None, out);
	case K_FILE: *out = file_readline(AS(File, it)); return AS(Str, *out)->len > 0;
	default: break;
	}
	if (protect(do_next, &it, out))
		return true;
	if (exc_is(*out, &e_StopIteration))
		return false;
	throw(*out);
}

Val to_list(Val v)
{
	Val r = mk_list(0), x;
	List *l = AS(List, r);
	if (!TYPE(v)->user && (IS(v, K_LIST) || IS(v, K_TUPLE))) {
		size_t n = length(v);
		r = mk_list(n);
		mcopy(AS(List, r)->a, IS(v, K_LIST) ? AS(List, v)->a : AS(Tuple, v)->a, n * sizeof(Val));
		return r;
	}
	Val it = get_iter(v);
	while (iter_next(it, &x))
		list_push(l, x);
	return r;
}

Val to_tuple(Val v)
{
	if (TYPE(v) == &t_tuple)
		return v;
	List *l = AS(List, TYPE(v) == &t_list ? v : to_list(v));
	Val t = mk_tuple(l->n);
	mcopy(AS(Tuple, t)->a, l->a, l->n * sizeof(Val));
	return t;
}

size_t length_native(Val v);

size_t length(Val v)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, "__len__");
		if (f) {
			int64_t n = int_val(call0(f), "length");
			if (n < 0)
				raise(&e_ValueError, "__len__() should return >= 0");
			return n;
		}
	}
	return length_native(v);
}

size_t length_native(Val v)
{
	switch (KIND(v)) {
	case K_STR: return AS(Str, v)->nch;
	case K_LIST: return AS(List, v)->n;
	case K_TUPLE: return AS(Tuple, v)->n;
	case K_DICT: case K_SET: return AS(Dict, v)->live;
	case K_VIEW: return AS(View, v)->d->live;
	case K_RANGE: return int_val(AS(Range, v)->len, "range length");
	default: raise(&e_TypeError, "object of type '%s' has no len()", type_name(v));
	}
}

/* ---------------- 下标与切片 ---------------- */

static int64_t slice_arg(Val v, int64_t dflt)
{
	if (v == None)
		return dflt;
	int64_t i;
	if (TYPE(v)->user) {
		Val f = find_special(v, "__index__");
		if (f)
			v = call0(f);
	}
	if (!IS(v, K_INT) && !IS(v, K_BOOL))
		raise(&e_TypeError, "slice indices must be integers or None or have an __index__ method");
	if (!int_fits(v, &i))
		i = int_sign(v) < 0 ? INT64_MIN / 2 : INT64_MAX / 2;
	return i;
}

int64_t slice_bounds(Slice *s, int64_t n, int64_t *start, int64_t *step)
{
	int64_t st = slice_arg(s->step, 1);
	if (st == 0)
		raise(&e_ValueError, "slice step cannot be zero");
	int64_t lo = st > 0 ? 0 : -1, hi = st > 0 ? n : n - 1;
	int64_t a = slice_arg(s->start, st > 0 ? lo : hi), b = slice_arg(s->stop, st > 0 ? hi : lo);
	if (s->start != None) {
		if (a < 0)
			a += n;
		a = a < lo ? lo : a > hi ? hi : a;
	}
	if (s->stop != None) {
		if (b < 0)
			b += n;
		b = b < lo ? lo : b > hi ? hi : b;
	}
	*start = a;
	*step = st;
	if (st > 0)
		return a < b ? (b - a - 1) / st + 1 : 0;
	return b < a ? (a - b - 1) / (st == INT64_MIN ? INT64_MAX : -st) + 1 : 0;
}

static int64_t index_of(Val i, int64_t n, const char *what)
{
	if (TYPE(i)->user) {
		Val f = find_special(i, "__index__");
		if (f)
			i = call0(f);
	}
	if (!IS(i, K_INT) && !IS(i, K_BOOL))
		raise(&e_TypeError, "%s indices must be integers or slices, not %s", what, type_name(i));
	int64_t k;
	if (!int_fits(i, &k))
		raise(&e_IndexError, "cannot fit 'int' into an index-sized integer");
	if (k < 0)
		k += n;
	if (k < 0 || k >= n)
		raise(&e_IndexError, "%s index out of range", what);
	return k;
}

Val get_item_native(Val v, Val i);

Val get_item(Val v, Val i)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, "__getitem__");
		if (f)
			return call1(f, i);
	}
	return get_item_native(v, i);
}

Val get_item_native(Val v, Val i)
{
	int64_t start, step, n;
	switch (KIND(v)) {
	case K_LIST: {
		List *l = AS(List, v);
		if (IS_SM(i)) {
			int64_t k = SMV(i);
			if (k < 0)
				k += l->n;
			if (k >= 0 && (size_t)k < l->n)
				return l->a[k];
		}
		if (IS(i, K_SLICE)) {
			n = slice_bounds(AS(Slice, i), l->n, &start, &step);
			Val r = mk_list(n);
			for (int64_t k = 0; k < n; k++)
				AS(List, r)->a[k] = l->a[start + k * step];
			return r;
		}
		return l->a[index_of(i, l->n, "list")];
	}
	case K_TUPLE: {
		Tuple *l = AS(Tuple, v);
		if (IS(i, K_SLICE)) {
			n = slice_bounds(AS(Slice, i), l->n, &start, &step);
			Val r = mk_tuple(n);
			for (int64_t k = 0; k < n; k++)
				AS(Tuple, r)->a[k] = l->a[start + k * step];
			return r;
		}
		return l->a[index_of(i, l->n, "tuple")];
	}
	case K_STR: {
		Str *s = AS(Str, v);
		if (IS(i, K_SLICE)) {
			n = slice_bounds(AS(Slice, i), s->nch, &start, &step);
			if (step == 1 || n <= 1) {
				if (n == 0)
					return mk_strn("", 0);
				uint32_t a = str_off(s, start), b = str_off(s, start + n);
				return mk_strn(s->s + a, b - a);
			}
			Buf b = {0};
			if (s->nch == s->len) {
				for (int64_t k = 0; k < n; k++)
					buf_putc(&b, s->s[start + k * step]);
			} else {
				uint32_t *off = gc_atomic((s->nch + 1) * 4), o = 0;
				for (uint32_t k = 0; k < s->nch; k++)
					off[k] = o, o += utf8_len(s->s + o, s->s + s->len);
				off[s->nch] = s->len;
				for (int64_t k = 0; k < n; k++)
					buf_put(&b, s->s + off[start + k * step], off[start + k * step + 1] - off[start + k * step]);
			}
			return buf_val(&b);
		}
		uint32_t o = str_off(s, index_of(i, s->nch, "string"));
		return mk_strn(s->s + o, utf8_len(s->s + o, s->s + s->len));
	}
	case K_DICT: {
		Val r = dict_get(AS(Dict, v), i);
		if (r)
			return r;
		Val f = find_special(v, "__missing__");
		if (f)
			return call1(f, i);
		raise_val(&e_KeyError, i);
	}
	case K_RANGE: {
		Range *r = AS(Range, v);
		if (IS(i, K_SLICE)) {
			n = slice_bounds(AS(Slice, i), length(v), &start, &step);
			Range *q = new_obj(&t_range, sizeof(Range));
			q->start = int_add(r->start, int_mul(mk_int(start), r->step));
			q->step = int_mul(r->step, mk_int(step));
			q->stop = int_add(q->start, int_mul(mk_int(n), q->step));
			q->len = mk_int(n);
			return (Val)q;
		}
		return int_add(r->start, int_mul(mk_int(index_of(i, length(v), "range")), r->step));
	}
	case K_TYPE: { // list[int] 这样的类型标注; 类也可以定义__class_getitem__
		Val f = type_lookup(AS(Type, v), lit("__class_getitem__"));
		if (f) {
			Val a[2] = {v, i};
			return call(IS(f, K_CLASSM) ? AS(Wrap, f)->fn : f, 2, a, NULL);
		}
		return v;
	}
	default: raise(&e_TypeError, "'%s' object is not subscriptable", type_name(v));
	}
}

void set_item(Val v, Val i, Val x)
{
	if (TYPE(v)->user) {
		Val f = find_special(v, x ? "__setitem__" : "__delitem__");
		if (f) {
			Val a[2] = {i, x};
			call(f, x ? 2 : 1, a, NULL);
			return;
		}
	}
	set_item_native(v, i, x);
}

void set_item_native(Val v, Val i, Val x)
{
	if (IS(v, K_DICT)) {
		if (x)
			dict_set(AS(Dict, v), i, x);
		else if (!dict_del(AS(Dict, v), i))
			raise_val(&e_KeyError, i);
		return;
	}
	if (!IS(v, K_LIST))
		raise(&e_TypeError, "'%s' object does not support item %s", type_name(v), x ? "assignment" : "deletion");
	List *l = AS(List, v);
	if (!IS(i, K_SLICE)) {
		if (x && IS_SM(i) && SMV(i) >= 0 && (size_t)SMV(i) < l->n) {
			l->a[SMV(i)] = x;
			return;
		}
		int64_t k = index_of(i, l->n, x ? "list assignment" : "list");
		if (x) {
			l->a[k] = x;
		} else {
			mcopy(l->a + k, l->a + k + 1, (l->n - k - 1) * sizeof(Val));
			l->n--;
		}
		return;
	}
	int64_t start, step, n = slice_bounds(AS(Slice, i), l->n, &start, &step);
	List *src = x ? AS(List, to_list(x)) : NULL;
	size_t m = src ? src->n : 0;
	if (step == 1) { // 连续的一段: 可以换成不同的长度
		Val r = mk_list(l->n - n + m);
		Val *a = AS(List, r)->a;
		mcopy(a, l->a, start * sizeof(Val));
		if (src)
			mcopy(a + start, src->a, m * sizeof(Val));
		mcopy(a + start + m, l->a + start + n, (l->n - start - n) * sizeof(Val));
		l->a = a, l->n = AS(List, r)->n, l->cap = AS(List, r)->cap;
		return;
	}
	if (x) {
		if ((int64_t)m != n)
			raise(&e_ValueError, "attempt to assign sequence of size %d to extended slice of size %d", (int)m, (int)n);
		for (int64_t k = 0; k < n; k++)
			l->a[start + k * step] = src->a[k];
		return;
	}
	for (int64_t k = 0; k < n; k++)
		l->a[start + k * step] = 0; // 元素不会是0, 用它作为删除标记
	size_t w = 0;
	for (size_t k = 0; k < l->n; k++)
		if (l->a[k])
			l->a[w++] = l->a[k];
	l->n = w;
}

/* ---------------- 转换成字符串 ---------------- */

static Val repr_str(Str *s)
{
	bool sq = false, dq = false;
	for (uint32_t i = 0; i < s->len; i++)
		sq |= s->s[i] == '\'', dq |= s->s[i] == '"';
	char q = sq && !dq ? '"' : '\'';
	Buf b = {0};
	buf_putc(&b, q);
	for (uint32_t i = 0; i < s->len; i++) {
		unsigned char c = s->s[i];
		if (c == q || c == '\\')
			buf_putc(&b, '\\'), buf_putc(&b, c);
		else if (c == '\n')
			buf_puts(&b, "\\n");
		else if (c == '\t')
			buf_puts(&b, "\\t");
		else if (c == '\r')
			buf_puts(&b, "\\r");
		else if (c < 32 || c == 127)
			buf_fmt(&b, "\\x%c%c", "0123456789abcdef"[c >> 4], "0123456789abcdef"[c & 15]);
		else
			buf_putc(&b, c);
	}
	buf_putc(&b, q);
	return buf_val(&b);
}

/* 正在转换的容器记在G.active里: 遇到包含自己的列表时输出 [...] */

static void repr_seq(Buf *b, Val v)
{
	Val it = get_iter(v), x;
	for (bool first = true; iter_next(it, &x); first = false) {
		if (!first)
			buf_puts(b, ", ");
		buf_str(b, repr_of(x));
	}
}

static Val repr_container(Val v)
{
	Buf b = {0};
	Kind k = KIND(v);
	uint32_t pos = 0;
	DEnt *e;
	switch (k) {
	case K_LIST:
		buf_putc(&b, '[');
		for (size_t i = 0; i < AS(List, v)->n; i++) {
			if (i)
				buf_puts(&b, ", ");
			buf_str(&b, repr_of(AS(List, v)->a[i]));
		}
		buf_putc(&b, ']');
		break;
	case K_TUPLE:
		buf_putc(&b, '(');
		for (size_t i = 0; i < AS(Tuple, v)->n; i++) {
			if (i)
				buf_puts(&b, ", ");
			buf_str(&b, repr_of(AS(Tuple, v)->a[i]));
		}
		buf_puts(&b, AS(Tuple, v)->n == 1 ? ",)" : ")");
		break;
	case K_DICT:
		buf_putc(&b, '{');
		for (bool first = true; dict_next(AS(Dict, v), &pos, &e); first = false) {
			if (!first)
				buf_puts(&b, ", ");
			Val x = e->v;
			buf_str(&b, repr_of(e->k));
			buf_puts(&b, ": ");
			buf_str(&b, repr_of(x));
		}
		buf_putc(&b, '}');
		break;
	case K_SET: {
		bool plain = TYPE(v) == &t_set;
		int pos2 = 0;
		if (AS(Dict, v)->live == 0) {
			buf_fmt(&b, "%s()", type_name(v));
			break;
		}
		if (!plain)
			buf_fmt(&b, "%s(", type_name(v));
		buf_putc(&b, '{');
		while (dict_next(AS(Dict, v), &pos, &e)) {
			if (pos2++ > 0)
				buf_puts(&b, ", ");
			buf_str(&b, repr_of(e->k));
		}
		buf_puts(&b, plain ? "}" : "})");
		break;
	}
	default: // 字典视图
		buf_puts(&b, AS(View, v)->what == 0 ? "dict_keys([" : AS(View, v)->what == 1 ? "dict_values([" : "dict_items([");
		repr_seq(&b, v);
		buf_puts(&b, "])");
		break;
	}
	return buf_val(&b);
}

static void buf_addr(Buf *b, Val v)
{
	buf_puts(b, " at 0x");
	buf_str(b, int_str(mk_int((int64_t)v), 16));
	buf_putc(b, '>');
}

/* 模块名.类名; 内置类型没有模块名 */
Val type_fullname(Type *t)
{
	if (!t->user)
		return (Val)t->name;
	Val m = dget(t->d, "__module__"), q = dget(t->d, "__qualname__");
	Buf b = {0};
	if (m && IS(m, K_STR))
		buf_fmt(&b, "%S.", m);
	buf_str(&b, q && IS(q, K_STR) ? q : (Val)t->name);
	return buf_val(&b);
}

Val default_repr(Val v)
{
	Buf b = {0};
	switch (KIND(v)) {
	case K_NONE: return mk_str("None");
	case K_BOOL: return mk_str(v == True ? "True" : "False");
	case K_NOTIMPL: return mk_str("NotImplemented");
	case K_ELLIPSIS: return mk_str("Ellipsis");
	case K_INT: return int_str(v, 10);
	case K_FLOAT: return float_repr(AS(Float, v)->v);
	case K_STR: return repr_str(AS(Str, v));
	case K_LIST: case K_TUPLE: case K_DICT: case K_SET: case K_VIEW: {
		for (int i = 0; i < G.nactive; i++)
			if (G.active[i] == v)
				return mk_str(IS(v, K_LIST) ? "[...]" : IS(v, K_DICT) ? "{...}" : "(...)");
		if (G.nactive >= 200)
			raise(&e_RecursionError, "maximum recursion depth exceeded while getting the repr of an object");
		G.active[G.nactive++] = v;
		Val r = repr_container(v);
		G.nactive--;
		return r;
	}
	case K_RANGE: {
		Range *r = AS(Range, v);
		buf_fmt(&b, "range(%R, %R", r->start, r->stop);
		if (r->step != SM(1))
			buf_fmt(&b, ", %R", r->step);
		buf_putc(&b, ')');
		return buf_val(&b);
	}
	case K_SLICE:
		buf_fmt(&b, "slice(%R, %R, %R)", AS(Slice, v)->start, AS(Slice, v)->stop, AS(Slice, v)->step);
		return buf_val(&b);
	case K_TYPE:
		buf_puts(&b, "<class '");
		buf_str(&b, type_fullname(AS(Type, v)));
		buf_puts(&b, "'>");
		return buf_val(&b);
	case K_FUNC:
		buf_fmt(&b, "<function %s", AS(Func, v)->qual->s);
		buf_addr(&b, v);
		return buf_val(&b);
	case K_BUILTIN:
		buf_fmt(&b, "<built-in function %s>", AS(Builtin, v)->def->name);
		return buf_val(&b);
	case K_BOUND:
		if (IS(AS(Bound, v)->fn, K_BUILTIN))
			buf_fmt(&b, "<built-in method %s of %s object", AS(Builtin, AS(Bound, v)->fn)->def->name, type_name(AS(Bound, v)->self));
		else
			buf_fmt(&b, "<bound method %S of %R", get_attr(AS(Bound, v)->fn, lit("__qualname__")), AS(Bound, v)->self);
		if (IS(AS(Bound, v)->fn, K_BUILTIN))
			buf_addr(&b, AS(Bound, v)->self);
		else
			buf_putc(&b, '>');
		return buf_val(&b);
	case K_MODULE:
		buf_fmt(&b, "<module '%s'>", AS(Module, v)->name->s);
		return buf_val(&b);
	case K_GEN:
		buf_fmt(&b, "<generator object %s", AS(Gen, v)->f ? AS(Gen, v)->f->code->qual->s : "(finished)");
		buf_addr(&b, v);
		return buf_val(&b);
	case K_EXC: {
		Tuple *a = AS(Tuple, AS(Exc, v)->args);
		buf_puts(&b, type_name(v));
		if (a->n == 1)
			buf_fmt(&b, "(%R)", a->a[0]);
		else
			buf_str(&b, repr_of((Val)a));
		return buf_val(&b);
	}
	case K_FILE:
		buf_fmt(&b, "<file '%s' mode '%c'>", AS(File, v)->name->s, AS(File, v)->mode);
		return buf_val(&b);
	default: break;
	}
	buf_fmt(&b, "<%S object", type_fullname(TYPE(v)));
	buf_addr(&b, v);
	return buf_val(&b);
}

Val repr_of(Val v)
{
	stack_check();
	if (TYPE(v)->user) {
		Val f = find_special(v, "__repr__");
		if (f) {
			Val r = call0(f);
			if (!IS(r, K_STR))
				raise(&e_TypeError, "__repr__ returned non-string (type %s)", type_name(r));
			return r;
		}
	}
	return default_repr(v);
}

Val str_exc(Val v)
{
	Tuple *a = AS(Tuple, AS(Exc, v)->args);
	if (a->n == 0)
		return mk_strn("", 0);
	if (a->n == 1)
		return exc_is(v, &e_KeyError) ? repr_of(a->a[0]) : str_of(a->a[0]);
	if (a->n == 2 && exc_is(v, &e_OSError)) {
		Buf b = {0};
		Val name = AS(Obj, v)->dict ? dget(AS(Obj, v)->dict, "filename") : 0;
		buf_fmt(&b, "[Errno %S] %S", a->a[0], a->a[1]);
		if (name && name != None)
			buf_fmt(&b, ": %R", name);
		return buf_val(&b);
	}
	return repr_of((Val)a);
}

Val str_of(Val v)
{
	if (IS(v, K_STR) && !TYPE(v)->user)
		return v;
	if (TYPE(v)->user) {
		Val f = find_special(v, "__str__");
		if (f) {
			Val r = call0(f);
			if (!IS(r, K_STR))
				raise(&e_TypeError, "__str__ returned non-string (type %s)", type_name(r));
			return r;
		}
	}
	if (IS(v, K_STR))
		return mk_strn(STR(v), AS(Str, v)->len);
	if (IS(v, K_EXC))
		return str_exc(v);
	return repr_of(v);
}

/* ---------------- 初始化 ---------------- */

void object_init(void)
{
	gc_root(&G, sizeof(G));
	/* 类型的名字、字典需要t_str、t_dict、t_tuple, 而它们自己也是类型: 先填好类型指针与种类 */
	t_str.kind = K_STR, t_dict.kind = K_DICT, t_tuple.kind = K_TUPLE, t_list.kind = K_LIST, t_type.kind = K_TYPE;
	G.interned = AS(Dict, mk_dict());
	type_init(&t_object, "object", K_OBJECT, NULL);
	static const struct { Type *t; const char *name; Kind k; } all[] = {
		{&t_type, "type", K_TYPE}, {&t_none, "NoneType", K_NONE}, {&t_int, "int", K_INT}, {&t_float, "float", K_FLOAT},
		{&t_str, "str", K_STR}, {&t_list, "list", K_LIST}, {&t_tuple, "tuple", K_TUPLE}, {&t_dict, "dict", K_DICT},
		{&t_set, "set", K_SET}, {&t_frozenset, "frozenset", K_SET}, {&t_range, "range", K_RANGE}, {&t_slice, "slice", K_SLICE},
		{&t_func, "function", K_FUNC}, {&t_builtin, "builtin_function_or_method", K_BUILTIN}, {&t_bound, "method", K_BOUND},
		{&t_module, "module", K_MODULE}, {&t_iter, "iterator", K_ITER}, {&t_gen, "generator", K_GEN},
		{&t_property, "property", K_PROPERTY}, {&t_static, "staticmethod", K_STATIC}, {&t_classm, "classmethod", K_CLASSM},
		{&t_super, "super", K_SUPER}, {&t_file, "file", K_FILE}, {&t_cell, "cell", K_CELL}, {&t_view, "dict_view", K_VIEW},
		{&t_notimpl, "NotImplementedType", K_NOTIMPL}, {&t_ellipsis, "ellipsis", K_ELLIPSIS},
	};
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
		type_init(all[i].t, all[i].name, all[i].k, &t_object);
	type_init(&t_bool, "bool", K_BOOL, &t_int);
	Type *const root = &t_object;
#define e_0 (*root)
#define X(n, b) type_init(&e_##n, #n, K_EXC, &e_##b);
	EXC_LIST(X)
#undef X
#undef e_0
}
