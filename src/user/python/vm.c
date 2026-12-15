/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	虚拟机: 执行字节码, 函数调用, 异常, 生成器, 运算

	Python函数调用Python函数时只是换一个栈帧, 不递归C函数; 只有经过C代码的调用
	(例如sorted的key函数、__init__、运算符重载) 才会嵌套一层run()。

	异常: C代码用throw()跳回最近的恢复点 (run()或protect()里的setjmp)。run()落地后沿栈帧
	寻找用TRY登记的处理入口, 找到就从那里继续执行, 否则跳到更外层的恢复点。
*/
#include "op.h"
#include "py.h"

volatile bool interrupted;

/* ---------------- 异常 ---------------- */

bool exc_is(Val e, Type *t) { return is_subtype(TYPE(e), t); }

Val mk_exc(Type *t, Val args)
{
	Exc *e = new_obj(t, sizeof(Exc));
	e->args = args;
	return (Val)e;
}

__attribute__((noinline)) void throw(Val e)
{
	if (!G.jump) {
		os_abort("exception without handler");
	}
	G.exc = e;
	__builtin_longjmp(G.jump->buf, 1);
}

/* 抛出一个新的异常: 记下当时正在处理哪个异常 */
static void __attribute__((noreturn)) throw_new(Val v)
{
	Exc *e = AS(Exc, v);
	Val h = 0;
	for (Frame *f = G.frame; f && !h; f = f->back)
		h = f->handled;
	if (h && h != v && !e->context) {
		Val x = h; // 不能形成环
		while (x && x != v)
			x = AS(Exc, x)->context;
		if (!x)
			e->context = h;
	}
	throw(v);
}

void raise_val(Type *t, Val arg)
{
	Val args = mk_tuple(1);
	AS(Tuple, args)->a[0] = arg;
	throw_new(mk_exc(t, args));
}

void raise(Type *t, const char *fmt, ...)
{
	Buf b = {0};
	va_list ap;
	va_start(ap, fmt);
	buf_vfmt(&b, fmt, ap);
	va_end(ap);
	if (b.n == 0 && t != &e_StopIteration)
		throw_new(mk_exc(t, mk_tuple(0)));
	raise_val(t, buf_val(&b));
}

void stack_check(void)
{
	if ((char *)__builtin_frame_address(0) < G.stack_limit)
		raise(&e_RecursionError, "maximum recursion depth exceeded");
}

bool take_interrupt(void)
{
	bool was = interrupted;
	interrupted = false;
	return was;
}

static void jump_push(Jump *j)
{
	j->prev = G.jump;
	j->frame = G.frame;
	j->ftop = G.ftop;
	j->depth = G.depth;
	j->nactive = G.nactive;
	G.jump = j;
}

static void jump_restore(Jump *j)
{
	G.jump = j->prev;
	G.frame = j->frame;
	G.ftop = j->ftop;
	G.depth = j->depth;
	G.nactive = j->nactive;
}

__attribute__((noinline)) bool protect(Val (*fn)(void *), void *arg, Val *out)
{
	Jump j;
	Val *volatile result = out;
	jump_push(&j);
	if (__builtin_setjmp(j.buf) == 0) {
		Val v = fn(arg);
		G.jump = j.prev;
		*result = v;
		return true;
	}
	jump_restore(&j);
	G.reraise = false;
	*result = G.exc;
	return false;
}

static int frame_line(Frame *f)
{
	uint32_t i = f->pc - f->code->op;
	return f->code->line[i ? i - 1 : 0];
}

static void add_traceback(Exc *e, Frame *f)
{
	if (!e->tb)
		e->tb = mk_list(0);
	list_push(AS(List, e->tb), (Val)f->code);
	list_push(AS(List, e->tb), SM(frame_line(f)));
}

static void err(const char *s) { print_error_text(s, slen(s)); }
static void err_val(Val s) { print_error_text(STR(s), AS(Str, s)->len); }

/* 输出源文件的一行 (去掉缩进) */
static void show_line(Str *file, int line)
{
	size_t n;
	if (file->s[0] == '<')
		return;
	char *s = os_read_file(file->s, &n);
	if (!s)
		return;
	char *e = s + n;
	while (--line > 0) {
		while (s < e && *s != '\n')
			s++;
		s++;
	}
	while (s < e && (*s == ' ' || *s == '\t'))
		s++;
	size_t k = 0;
	while (s + k < e && s[k] != '\n')
		k++;
	if (k) {
		err("    ");
		print_error_text(s, k);
		err("\n");
	}
}

static Val exc_line(void *p)
{
	Val v = *(Val *)p;
	Buf b = {0};
	buf_str(&b, type_fullname(TYPE(v)));
	Val s = str_of(v);
	if (AS(Str, s)->len)
		buf_fmt(&b, ": %S", s);
	return buf_val(&b);
}

void print_exception(Val v)
{
	Exc *e = AS(Exc, v);
	if (e->cause) {
		print_exception(e->cause);
		err("\nThe above exception was the direct cause of the following exception:\n\n");
	} else if (e->context && !e->suppress) {
		print_exception(e->context);
		err("\nDuring handling of the above exception, another exception occurred:\n\n");
	}
	List *tb = e->tb ? AS(List, e->tb) : NULL;
	if (tb && tb->n) {
		err("Traceback (most recent call last):\n");
		Val last = 0;
		int lastline = 0, same = 0;
		for (size_t i = tb->n; i > 0; i -= 2) {
			Code *c = AS(Code, tb->a[i - 2]);
			int line = (int)SMV(tb->a[i - 1]);
			same = (Val)c == last && line == lastline ? same + 1 : 0;
			last = (Val)c, lastline = line;
			if (same < 3) {
				Buf b = {0};
				buf_fmt(&b, "  File \"%s\", line %d, in %s\n", c->file->s, line, c->name->s);
				err_val(buf_val(&b));
				show_line(c->file, line);
			}
			bool end = i == 2 || tb->a[i - 4] != last || SMV(tb->a[i - 3]) != line;
			if (end && same >= 3) {
				Buf b = {0};
				buf_fmt(&b, "  [Previous line repeated %d more time%s]\n", same - 2, same == 3 ? "" : "s");
				err_val(buf_val(&b));
			}
		}
	}
	if (exc_is(v, &e_SyntaxError) && e->o.dict && dget(e->o.dict, "lineno")) {
		Buf b = {0};
		int line = (int)SMV(dget(e->o.dict, "lineno"));
		buf_fmt(&b, "  File \"%S\", line %d\n", dget(e->o.dict, "filename"), line);
		err_val(buf_val(&b));
		show_line(AS(Str, dget(e->o.dict, "filename")), line);
	}
	Val s;
	if (!protect(exc_line, &v, &s))
		s = mk_str("<exception str() failed>");
	err_val(s);
	err("\n");
}

/* ---------------- 调用 ---------------- */

#define STACK(f) ((f)->fast + (f)->code->nfast)

static Frame *frame_new(Code *c, Dict *globals, Dict *locals, bool heap)
{
	size_t size = sizeof(Frame) + (c->nfast + c->nstack) * sizeof(Val);
	if (G.depth >= G.limit || G.ftop + size > G.fend)
		raise(&e_RecursionError, "maximum recursion depth exceeded");
	Frame *f;
	if (heap) {
		f = gc_alloc(size);
	} else {
		f = (Frame *)G.ftop;
		G.ftop += size;
		for (uint32_t i = 0; i < c->nfast; i++)
			f->fast[i] = 0;
	}
	f->code = c;
	f->globals = globals;
	f->locals = locals;
	f->cells = NULL;
	f->pc = c->op;
	f->sp = 0;
	f->nblock = 0;
	f->handled = 0;
	f->entry = false;
	f->gen = NULL;
	return f;
}

/* 让f成为当前栈帧 */
static void frame_enter(Frame *f)
{
	f->back = G.frame;
	G.frame = f;
	G.depth++;
}

static void frame_leave(Frame *f)
{
	G.frame = f->back;
	G.depth--;
	if (!f->gen)
		G.ftop = (char *)f;
}

static void make_cells(Frame *f, Code *c, Val *closure)
{
	if (c->ncell == 0) {
		f->cells = closure;
		return;
	}
	f->cells = gc_alloc((c->ncell + c->nfree) * sizeof(Val));
	for (uint32_t i = 0; i < c->ncell; i++)
		f->cells[i] = mk_cell(c->cellparam[i] >= 0 ? f->fast[c->cellparam[i]] : 0);
	for (uint32_t i = 0; i < c->nfree; i++)
		f->cells[c->ncell + i] = closure[i];
}

static void __attribute__((noreturn)) missing_args(Func *fn, Frame *f, uint32_t from, uint32_t to, const char *kind)
{
	Code *c = fn->code;
	uint32_t n = 0, k = 0;
	for (uint32_t i = from; i < to; i++)
		n += f->fast[i] == 0;
	Buf b = {0};
	for (uint32_t i = from; i < to; i++) {
		if (f->fast[i])
			continue;
		if (k)
			buf_puts(&b, k + 1 < n ? ", " : n > 2 ? ", and " : " and ");
		buf_fmt(&b, "'%s'", c->fast[i]->s);
		k++;
	}
	raise(&e_TypeError, "%s() missing %d required %s argument%s: %S", fn->qual->s, (int)n, kind, n == 1 ? "" : "s", buf_val(&b));
}

/* 把实参放进新栈帧的局部变量; self不为0时是第一个参数 */
static void bind_args(Frame *f, Func *fn, Val self, int argc, Val *argv, Dict *kw)
{
	Code *c = fn->code;
	uint32_t np = c->nparam, total = argc + (self != 0), have = 0;
	if (self && np > 0)
		f->fast[have++] = self;
	int used = (int)have - (self != 0); // 已经放进去的argv个数; self放进*args时是-1
	while (have < np && used < argc)
		f->fast[have++] = argv[used++];
	if (c->varargs) {
		int rest = argc - (used < 0 ? 0 : used), off = used < 0;
		Val t = mk_tuple(rest + off);
		if (off)
			AS(Tuple, t)->a[0] = self;
		mcopy(AS(Tuple, t)->a + off, argv + (used < 0 ? 0 : used), rest * sizeof(Val));
		f->fast[np + c->nkwonly] = t;
	}
	Dict *extra = NULL;
	if (c->varkw)
		f->fast[np + c->nkwonly + c->varargs] = (Val)(extra = AS(Dict, mk_dict()));
	if (kw && kw->live) {
		uint32_t pos = 0;
		for (DEnt *e; dict_next(kw, &pos, &e);) {
			Val name = e->k;
			if (!IS(name, K_STR))
				raise(&e_TypeError, "keywords must be strings");
			uint32_t i = c->nposonly;
			for (; i < np + c->nkwonly; i++)
				if ((Val)c->fast[i] == name || str_cmp(c->fast[i], AS(Str, name)) == 0)
					break;
			if (i < np + c->nkwonly) {
				if (f->fast[i])
					raise(&e_TypeError, "%s() got multiple values for argument '%S'", fn->qual->s, name);
				f->fast[i] = e->v;
			} else if (extra) {
				dict_set(extra, name, e->v);
			} else {
				Buf b = {0};
				for (i = 0; i < c->nposonly; i++)
					if (dict_get(kw, (Val)c->fast[i]))
						buf_fmt(&b, b.n ? ", %s" : "%s", c->fast[i]->s);
				if (b.n)
					raise(&e_TypeError, "%s() got some positional-only arguments passed as keyword arguments: '%S'", fn->qual->s, buf_val(&b));
				raise(&e_TypeError, "%s() got an unexpected keyword argument '%S'", fn->qual->s, name);
			}
		}
	}
	uint32_t ndef = fn->defaults ? AS(Tuple, fn->defaults)->n : 0;
	if (total > np && !c->varargs) {
		if (ndef)
			raise(&e_TypeError, "%s() takes from %d to %d positional arguments but %d %s given", fn->qual->s, (int)(np - ndef), (int)np,
				(int)total, total == 1 ? "was" : "were");
		raise(&e_TypeError, "%s() takes %d positional argument%s but %d %s given", fn->qual->s, (int)np, np == 1 ? "" : "s",
			(int)total, total == 1 ? "was" : "were");
	}
	for (uint32_t i = np - ndef; i < np; i++)
		if (!f->fast[i])
			f->fast[i] = AS(Tuple, fn->defaults)->a[i - (np - ndef)];
	for (uint32_t i = 0; i < np; i++)
		if (!f->fast[i])
			missing_args(fn, f, 0, np, "positional");
	for (uint32_t i = np; i < np + c->nkwonly; i++)
		if (!f->fast[i] && fn->kwdef)
			f->fast[i] = dict_get(fn->kwdef, (Val)c->fast[i]);
	for (uint32_t i = np; i < np + c->nkwonly; i++)
		if (!f->fast[i])
			missing_args(fn, f, np, np + c->nkwonly, "keyword-only");
}

/* 为调用创建栈帧, 还没有进入; 生成器函数返回NULL, *gen是生成器对象 */
static Frame *prepare(Func *fn, Val self, int argc, Val *argv, Dict *kw, Val *gen)
{
	Code *c = fn->code;
	char *top = G.ftop;
	Frame *f = frame_new(c, fn->globals, NULL, c->generator);
	bool simple = !kw && !c->varargs && !c->varkw && !c->nkwonly && (uint32_t)argc + (self != 0) == c->nparam;
	if (simple) {
		Val *p = f->fast;
		if (self)
			*p++ = self;
		for (int i = 0; i < argc; i++)
			p[i] = argv[i];
	} else { // 参数不符时抛出异常, 这时还没有进入新栈帧, 出错的位置算在调用者
		bind_args(f, fn, self, argc, argv, kw);
	}
	if (c->ncell + c->nfree)
		make_cells(f, c, fn->closure);
	if (!c->generator)
		return f;
	G.ftop = top;
	Gen *g = new_obj(&t_gen, sizeof(Gen));
	g->f = f;
	f->gen = g;
	*gen = (Val)g;
	return NULL;
}

static Val run(Val pending);

static Val call_builtin(Builtin *b, Val self, int argc, Val *argv, Dict *kw)
{
	const BDef *d = b->def;
	Val small[8], *a = argv;
	int n = argc + (self != 0), off = b->method; // 出错信息里不算self
	bool haskw = kw && kw->live;
	if (self || (haskw && d->max >= 0)) {
		int size = d->max > n ? d->max : n;
		a = size <= 8 ? small : gc_alloc(size * sizeof(Val));
		for (int i = 0; i < size; i++)
			a[i] = 0;
		if (self)
			a[0] = self;
		mcopy(a + (self != 0), argv, argc * sizeof(Val));
	}
	if (d->max >= 0 && n > d->max) {
		if (d->max == d->min)
			raise(&e_TypeError, d->max - off == 0 ? "%s() takes no arguments (%d given)" : d->max - off == 1 ?
				"%s() takes exactly one argument (%d given)" : "%s() got too many arguments (%d given)", d->name, n - off);
		raise(&e_TypeError, "%s expected at most %d argument%s, got %d", d->name, d->max - off, d->max - off == 1 ? "" : "s", n - off);
	}
	if (haskw && d->max >= 0) {
		if (!d->names)
			raise(&e_TypeError, "%s() takes no keyword arguments", d->name);
		uint32_t pos = 0;
		for (DEnt *e; dict_next(kw, &pos, &e);) {
			const char *s = d->names, *k = STR(e->k);
			int i = 0;
			for (; *s; i++) {
				size_t m = 0;
				while (s[m] && s[m] != ',')
					m++;
				if (AS(Str, e->k)->len == m && mcmp(k, s, m) == 0)
					break;
				s += s[m] ? m + 1 : m;
			}
			if (!*s)
				raise(&e_TypeError, "'%s' is an invalid keyword argument for %s()", k, d->name);
			if (a[i])
				raise(&e_TypeError, "argument for %s() given by name ('%s') and position (%d)", d->name, k, i + 1 - off);
			a[i] = e->v;
			if (i >= n)
				n = i + 1;
		}
		kw = NULL;
	}
	for (int i = 0; i < d->min; i++)
		if (i >= n || !a[i]) {
			if (d->min == d->max && d->min - off == 1)
				raise(&e_TypeError, "%s() takes exactly one argument (%d given)", d->name, n - off);
			raise(&e_TypeError, "%s expected at least %d argument%s, got %d", d->name, d->min - off, d->min - off == 1 ? "" : "s", n - off);
		}
	return d->fn(n, a, haskw && kw ? kw : NULL);
}

/* 调用类: 先__new__再__init__ */
static Val type_call(Type *t, int argc, Val *argv, Dict *kw)
{
	if (t == &t_type && argc == 1 && !kw)
		return (Val)TYPE(argv[0]);
	Val f = type_lookup(t, intern("__new__"));
	if (!f)
		raise(&e_TypeError, "cannot create '%s' instances", t->name->s);
	if (IS(f, K_STATIC))
		f = AS(Wrap, f)->fn;
	Val v = IS(f, K_BUILTIN) ? call_builtin(AS(Builtin, f), (Val)t, argc, argv, kw) : call_kw(f, argc, argv, kw, (Val)t);
	if (t == &t_type || !is_subtype(TYPE(v), t))
		return v;
	f = type_lookup(TYPE(v), intern("__init__"));
	if (f) {
		Val r = call_kw(f, argc, argv, kw, v);
		if (r != None)
			raise(&e_TypeError, "__init__() should return None, not '%s'", type_name(r));
	}
	return v;
}

Val call_kw(Val fn, int argc, Val *argv, Dict *kw, Val self)
{
	stack_check();
	if (kw && !kw->live)
		kw = NULL;
	switch (KIND(fn)) {
	case K_FUNC: {
		Val gen;
		Frame *f = prepare(AS(Func, fn), self, argc, argv, kw, &gen);
		if (!f)
			return gen;
		f->entry = true;
		frame_enter(f);
		return run(0);
	}
	case K_BUILTIN: return call_builtin(AS(Builtin, fn), self, argc, argv, kw);
	default: break;
	}
	if (self) { // 其他可调用对象: 把self并入参数
		Val *a = gc_alloc((argc + 1) * sizeof(Val));
		a[0] = self;
		mcopy(a + 1, argv, argc * sizeof(Val));
		return call_kw(fn, argc + 1, a, kw, 0);
	}
	switch (KIND(fn)) {
	case K_BOUND: return call_kw(AS(Bound, fn)->fn, argc, argv, kw, AS(Bound, fn)->self);
	case K_TYPE: return type_call(AS(Type, fn), argc, argv, kw);
	case K_STATIC: return call_kw(AS(Wrap, fn)->fn, argc, argv, kw, 0);
	default: break;
	}
	Val f = find_special(fn, "__call__");
	if (!f)
		raise(&e_TypeError, "'%s' object is not callable", type_name(fn));
	return call_kw(f, argc, argv, kw, 0);
}

Val call(Val fn, int argc, Val *argv, Dict *kw) { return call_kw(fn, argc, argv, kw, 0); }
Val call1(Val fn, Val a) { return call_kw(fn, 1, &a, NULL, 0); }
Val call0(Val fn) { return call_kw(fn, 0, NULL, NULL, 0); }

Val run_code(Code *c, Dict *globals, Dict *locals)
{
	stack_check();
	Frame *f = frame_new(c, globals, locals, false);
	if (c->ncell + c->nfree)
		make_cells(f, c, NULL);
	f->entry = true;
	frame_enter(f);
	return run(0);
}

/* ---------------- 生成器 ---------------- */

static bool gen_run(Gen *g, Val pending, Val *out)
{
	Frame *f = g->f;
	stack_check();
	if (G.depth >= G.limit)
		raise(&e_RecursionError, "maximum recursion depth exceeded");
	g->running = g->started = true;
	f->entry = true;
	frame_enter(f);
	*out = run(pending);
	return G.yielded;
}

bool gen_resume(Gen *g, Val send, Val *out)
{
	if (g->running)
		raise(&e_ValueError, "generator already executing");
	if (g->done) {
		*out = None;
		return false;
	}
	if (g->started)
		STACK(g->f)[g->f->sp++] = send;
	else if (send != None)
		raise(&e_TypeError, "can't send non-None value to a just-started generator");
	return gen_run(g, 0, out);
}

struct throw_arg { Gen *g; Val exc, out; bool more; };
static Val do_throw(void *p)
{
	struct throw_arg *a = p;
	a->more = gen_throw(a->g, a->exc, &a->out);
	return None;
}

bool gen_throw(Gen *g, Val exc, Val *out)
{
	if (g->running)
		raise(&e_ValueError, "generator already executing");
	if (g->done || !g->started) {
		g->done = true;
		g->f = NULL;
		throw(exc);
	}
	Frame *f = g->f;
	if ((*f->pc & 255) == I_YIELD_FROM && IS(STACK(f)[f->sp - 1], K_GEN)) { // 停在yield from: 先交给内层的生成器
		struct throw_arg a = {AS(Gen, STACK(f)[f->sp - 1]), exc, 0, false};
		Val e;
		g->running = true;
		bool ok = protect(do_throw, &a, &e);
		g->running = false;
		if (!ok) {
			exc = e;
		} else if (a.more) {
			*out = a.out;
			return true;
		} else {
			STACK(f)[f->sp - 1] = a.out; // 内层正常结束, 从yield from之后继续
			f->pc++;
			return gen_run(g, 0, out);
		}
	}
	return gen_run(g, exc, out);
}

void gen_close(Gen *g)
{
	if (g->done)
		return;
	if (!g->started) {
		g->done = true;
		g->f = NULL;
		return;
	}
	struct throw_arg a = {g, mk_exc(&e_GeneratorExit, mk_tuple(0)), 0, false};
	Val e;
	if (protect(do_throw, &a, &e)) {
		if (a.more)
			raise(&e_RuntimeError, "generator ignored GeneratorExit");
	} else if (!exc_is(e, &e_GeneratorExit) && !exc_is(e, &e_StopIteration)) {
		throw(e);
	}
}

/* ---------------- 运算 ---------------- */

static const char *const op_names[][3] = { // 方法名, 反向的方法名, 就地运算的方法名
	{"__add__", "__radd__", "__iadd__"}, {"__sub__", "__rsub__", "__isub__"}, {"__mul__", "__rmul__", "__imul__"},
	{"__truediv__", "__rtruediv__", "__itruediv__"}, {"__floordiv__", "__rfloordiv__", "__ifloordiv__"},
	{"__mod__", "__rmod__", "__imod__"}, {"__pow__", "__rpow__", "__ipow__"}, {"__lshift__", "__rlshift__", "__ilshift__"},
	{"__rshift__", "__rrshift__", "__irshift__"}, {"__and__", "__rand__", "__iand__"}, {"__or__", "__ror__", "__ior__"},
	{"__xor__", "__rxor__", "__ixor__"}, {"__matmul__", "__rmatmul__", "__imatmul__"},
};
static const char *const op_signs[] = {"+", "-", "*", "/", "//", "%", "** or pow()", "<<", ">>", "&", "|", "^", "@"};

static Val user_binop(int op, Val a, Val b, bool inplace)
{
	Val f, r;
	if (inplace && (f = find_special(a, op_names[op][2])) && (r = call1(f, b)) != NotImpl)
		return r;
	bool rfirst = TYPE(a) != TYPE(b) && is_subtype(TYPE(b), TYPE(a)); // 右边是左边的子类: 子类的方法优先
	if (rfirst && (f = find_special(b, op_names[op][1])) && (r = call1(f, a)) != NotImpl)
		return r;
	if ((f = find_special(a, op_names[op][0])) && (r = call1(f, b)) != NotImpl)
		return r;
	if (!rfirst && TYPE(a) != TYPE(b) && (f = find_special(b, op_names[op][1])) && (r = call1(f, a)) != NotImpl)
		return r;
	return 0;
}

static double to_double(Val v)
{
	return IS(v, K_FLOAT) ? AS(Float, v)->v : int_double(v);
}

static double copysign_(double a, double b) { return dfrom((dbits(a) & ~(1ull << 63)) | (dbits(b) & 1ull << 63)); }

/* 浮点的 // 与 %: 商向下取整, 余数与除数同号 */
static void float_divmod(double a, double b, double *q, double *r)
{
	if (b == 0)
		raise(&e_ZeroDivisionError, "float divmod()");
	double m = f_fmod(a, b), d = (a - m) / b;
	if (m != 0) {
		if ((b < 0) != (m < 0))
			m += b, d -= 1;
	} else {
		m = copysign_(0, b);
	}
	if (d != 0) {
		double fl = f_floor(d);
		if (d - fl > 0.5)
			fl += 1;
		d = fl;
	} else {
		d = copysign_(0, a / b);
	}
	*q = d, *r = m;
}

static Val float_op(int op, double a, double b)
{
	double q, r;
	switch (op) {
	case B_ADD: return mk_float(a + b);
	case B_SUB: return mk_float(a - b);
	case B_MUL: return mk_float(a * b);
	case B_DIV:
		if (b == 0)
			raise(&e_ZeroDivisionError, "float division by zero");
		return mk_float(a / b);
	case B_FLOOR:
		if (b == 0)
			raise(&e_ZeroDivisionError, "float floor division by zero");
		float_divmod(a, b, &q, &r);
		return mk_float(q);
	case B_MOD:
		if (b == 0)
			raise(&e_ZeroDivisionError, "float modulo");
		float_divmod(a, b, &q, &r);
		return mk_float(r);
	case B_POW:
		if (a == 0 && b < 0)
			raise(&e_ZeroDivisionError, "0.0 cannot be raised to a negative power");
		if (a < 0 && !is_inf(a) && !is_inf(b) && f_floor(b) != b)
			raise(&e_ValueError, "negative number cannot be raised to a fractional power (complex numbers are not supported)");
		r = f_pow(a, b);
		if (is_inf(r) && !is_inf(a) && !is_inf(b)) {
			Val t = mk_tuple2(SM(34), mk_str("Numerical result out of range"));
			throw_new(mk_exc(&e_OverflowError, t));
		}
		return mk_float(r);
	}
	return 0;
}

static Val int_op(int op, Val a, Val b)
{
	Val q, r;
	switch (op) {
	case B_ADD: return int_add(a, b);
	case B_SUB: return int_sub(a, b);
	case B_MUL: return int_mul(a, b);
	case B_DIV: return int_truediv(a, b);
	case B_FLOOR: int_divmod(a, b, &q, &r); return q;
	case B_MOD: int_divmod(a, b, &q, &r); return r;
	case B_POW:
		if (int_sign(b) < 0)
			return float_op(op, int_double(a), int_double(b));
		return int_pow(a, b, 0);
	case B_LSH: case B_RSH:
		if (int_sign(b) < 0)
			raise(&e_ValueError, "negative shift count");
		return int_shift(a, b, op == B_LSH);
	case B_AND: return int_bits('&', a, b);
	case B_OR: return int_bits('|', a, b);
	case B_XOR: return int_bits('^', a, b);
	}
	return 0;
}

static Val repeat(Val v, Val count)
{
	int64_t n, len = IS(v, K_STR) ? AS(Str, v)->len : (int64_t)length(v);
	if (!int_fits(count, &n))
		n = int_sign(count) < 0 ? 0 : INT64_MAX;
	if (n < 0)
		n = 0;
	if (len && n > (INT64_MAX >> 5) / len)
		raise(&e_MemoryError, "");
	if (IS(v, K_STR)) {
		Str *s = AS(Str, v), *r = str_alloc(len * n);
		if (len == 1)
			for (int64_t i = 0; i < n; i++)
				r->s[i] = s->s[0];
		else
			for (int64_t i = 0; i < n; i++)
				mcopy(r->s + i * len, s->s, len);
		return str_done(r);
	}
	Val r = IS(v, K_LIST) ? mk_list(len * n) : mk_tuple(len * n);
	Val *src = IS(v, K_LIST) ? AS(List, v)->a : AS(Tuple, v)->a, *dst = IS(v, K_LIST) ? AS(List, r)->a : AS(Tuple, r)->a;
	for (int64_t i = 0; i < n; i++)
		for (int64_t j = 0; j < len; j++)
			*dst++ = src[j];
	return r;
}

static Val set_op(int op, Val a, Val b, bool inplace)
{
	Dict *x = AS(Dict, a), *y = AS(Dict, b), *r;
	uint32_t pos = 0;
	DEnt *e;
	if (op == B_OR) {
		r = inplace && TYPE(a) == &t_set ? x : dict_copy(x, TYPE(a)->user ? &t_set : TYPE(a));
		while (dict_next(y, &pos, &e))
			dict_set(r, e->k, None);
		return (Val)r;
	}
	r = AS(Dict, mk_set(TYPE(a)->user ? &t_set : TYPE(a)));
	if (op == B_AND) {
		if (x->live > y->live) { // 遍历小的一边
			Dict *t = x;
			x = y, y = t;
		}
		while (dict_next(x, &pos, &e))
			if (dict_get(y, e->k))
				dict_set(r, e->k, None);
	} else { // B_SUB B_XOR
		while (dict_next(x, &pos, &e))
			if (!dict_get(y, e->k))
				dict_set(r, e->k, None);
		if (op == B_XOR)
			for (pos = 0; dict_next(y, &pos, &e);)
				if (!dict_get(x, e->k))
					dict_set(r, e->k, None);
	}
	if (inplace && TYPE(a) == &t_set) {
		Dict *d = AS(Dict, a);
		d->e = r->e, d->ix = r->ix, d->used = r->used, d->live = r->live, d->ecap = r->ecap, d->mask = r->mask;
		return a;
	}
	return (Val)r;
}

static Val view_set(Val v)
{
	if (!IS(v, K_VIEW) || AS(View, v)->what == 1)
		return v;
	Val s = mk_set(&t_set), it = get_iter(v), x;
	while (iter_next(it, &x))
		dict_set(AS(Dict, s), x, None);
	return s;
}

Val binop(int op, Val a, Val b, bool inplace)
{
	if (TYPE(a)->user || TYPE(b)->user) {
		Val r = user_binop(op, a, b, inplace);
		if (r)
			return r;
	}
	return binop_native(op, a, b, inplace);
}

Val binop_native(int op, Val a, Val b, bool inplace)
{
	Kind ka = KIND(a), kb = KIND(b);
	bool ia = ka == K_INT || ka == K_BOOL, ib = kb == K_INT || kb == K_BOOL;
	Val r = 0;
	if (ia && ib) {
		if (ka == K_BOOL && kb == K_BOOL && (op == B_AND || op == B_OR || op == B_XOR))
			return BOOL(op == B_AND ? a == True && b == True : op == B_OR ? a == True || b == True : a != b);
		r = int_op(op, a, b);
	} else if ((ia || ka == K_FLOAT) && (ib || kb == K_FLOAT)) {
		r = float_op(op, to_double(a), to_double(b));
	} else if (op == B_ADD) {
		if (ka == K_STR) {
			if (kb != K_STR)
				raise(&e_TypeError, "can only concatenate str (not \"%s\") to str", type_name(b));
			Str *x = AS(Str, a), *y = AS(Str, b), *s = str_alloc((size_t)x->len + y->len);
			mcopy(s->s, x->s, x->len);
			mcopy(s->s + x->len, y->s, y->len);
			s->nch = x->nch + y->nch;
			return (Val)s;
		}
		if (ka == K_LIST) {
			List *x = AS(List, a);
			if (inplace) {
				Val src = b == a ? to_list(b) : b, it = get_iter(src), v;
				while (iter_next(it, &v))
					list_push(x, v);
				return a;
			}
			if (kb != K_LIST)
				raise(&e_TypeError, "can only concatenate list (not \"%s\") to list", type_name(b));
			List *y = AS(List, b);
			r = mk_list(x->n + y->n);
			mcopy(AS(List, r)->a, x->a, x->n * sizeof(Val));
			mcopy(AS(List, r)->a + x->n, y->a, y->n * sizeof(Val));
		} else if (ka == K_TUPLE) {
			if (kb != K_TUPLE)
				raise(&e_TypeError, "can only concatenate tuple (not \"%s\") to tuple", type_name(b));
			Tuple *x = AS(Tuple, a), *y = AS(Tuple, b);
			r = mk_tuple(x->n + y->n);
			mcopy(AS(Tuple, r)->a, x->a, x->n * sizeof(Val));
			mcopy(AS(Tuple, r)->a + x->n, y->a, y->n * sizeof(Val));
		}
	} else if (op == B_MUL) {
		if ((ka == K_STR || ka == K_LIST || ka == K_TUPLE) && ib) {
			r = repeat(a, b);
			if (inplace && ka == K_LIST && !TYPE(a)->user) {
				List *x = AS(List, a), *y = AS(List, r);
				x->a = y->a, x->n = y->n, x->cap = y->cap;
				return a;
			}
		} else if ((kb == K_STR || kb == K_LIST || kb == K_TUPLE) && ia) {
			r = repeat(b, a);
		} else if (ka == K_STR || ka == K_LIST || ka == K_TUPLE) {
			raise(&e_TypeError, "can't multiply sequence by non-int of type '%s'", type_name(b));
		}
	} else if (op == B_MOD && ka == K_STR) {
		return str_percent(AS(Str, a), b);
	} else if (op == B_OR && ka == K_DICT && kb == K_DICT) {
		Dict *d = inplace ? AS(Dict, a) : dict_copy(AS(Dict, a), &t_dict);
		dict_update(d, b);
		return (Val)d;
	} else if (op == B_AND || op == B_OR || op == B_XOR || op == B_SUB) {
		Val x = view_set(a), y = view_set(b);
		if (IS(x, K_SET) && IS(y, K_SET))
			r = set_op(op, x, y, inplace && x == a);
		else if (op == B_OR && (ka == K_TYPE || a == None) && (kb == K_TYPE || b == None)) // int | None: 只用在类型标注里
			r = mk_tuple2(a, b);
	}
	if (r)
		return r;
	raise(&e_TypeError, "unsupported operand type(s) for %s%s: '%s' and '%s'", op == B_POW && inplace ? "**" : op_signs[op],
		inplace ? "=" : "", type_name(a), type_name(b));
}

Val neg(Val v)
{
	if (IS(v, K_FLOAT))
		return mk_float(-AS(Float, v)->v);
	return int_neg(v);
}

static Val unary(int op, Val v)
{
	if (op == '!')
		return BOOL(!is_true(v));
	if (TYPE(v)->user) {
		Val f = find_special(v, op == '-' ? "__neg__" : op == '+' ? "__pos__" : "__invert__");
		if (f)
			return call0(f);
	}
	Kind k = KIND(v);
	if (k == K_INT || k == K_BOOL)
		return op == '-' ? int_neg(v) : op == '+' ? int_add(v, SM(0)) : int_sub(SM(-1), v);
	if (k == K_FLOAT && op != '~')
		return op == '-' ? mk_float(-AS(Float, v)->v) : v;
	raise(&e_TypeError, "bad operand type for unary %c: '%s'", op, type_name(v));
}

/* ---------------- 各条指令的较复杂的部分 ---------------- */

static Val load_global(Frame *f, Val name)
{
	Val v = dict_get(f->globals, name);
	if (!v)
		v = dict_get(G.builtins, name);
	if (!v)
		raise(&e_NameError, "name '%S' is not defined", name);
	return v;
}

static void __attribute__((noreturn)) unbound(Frame *f, Str *name, bool outer)
{
	(void)f;
	if (outer)
		raise(&e_NameError, "free variable '%s' referenced before assignment in enclosing scope", name->s);
	raise(&e_UnboundLocalError, "local variable '%s' referenced before assignment", name->s);
}

static void unpack(Val v, int before, int after, bool star, Val *out) // 第一项放在out的最高处
{
	int want = before + after;
	if (!star && !TYPE(v)->user) {
		Val *a = NULL;
		size_t n = 0;
		if (IS(v, K_TUPLE))
			a = AS(Tuple, v)->a, n = AS(Tuple, v)->n;
		else if (IS(v, K_LIST))
			a = AS(List, v)->a, n = AS(List, v)->n;
		if (a && n == (size_t)want) {
			for (int i = 0; i < want; i++)
				out[want - 1 - i] = a[i];
			return;
		}
	}
	Val it;
	struct Obj *o = IS_SM(v) ? NULL : AS(Obj, v);
	if (!o || (!IS(v, K_LIST) && !IS(v, K_TUPLE) && !IS(v, K_STR) && !IS(v, K_DICT) && !IS(v, K_SET) && !IS(v, K_RANGE) &&
		!IS(v, K_ITER) && !IS(v, K_GEN) && !IS(v, K_VIEW) && !IS(v, K_FILE) && !find_special(v, "__iter__") && !find_special(v, "__getitem__")))
		raise(&e_TypeError, "cannot unpack non-iterable %s object", type_name(v));
	it = get_iter(v);
	List *l = AS(List, mk_list(0));
	Val x;
	while ((star || l->n <= (size_t)want) && iter_next(it, &x))
		list_push(l, x);
	if (l->n < (size_t)want)
		raise(&e_ValueError, "not enough values to unpack (expected %s%d, got %d)", star ? "at least " : "", want, (int)l->n);
	if (!star && l->n > (size_t)want)
		raise(&e_ValueError, "too many values to unpack (expected %d)", want);
	if (!star) {
		for (int i = 0; i < want; i++)
			out[want - 1 - i] = l->a[i];
		return;
	}
	size_t mid = l->n - want;
	Val m = mk_list(mid);
	mcopy(AS(List, m)->a, l->a + before, mid * sizeof(Val));
	for (int i = 0; i < before; i++)
		out[want - i] = l->a[i];
	out[after] = m;
	for (int i = 0; i < after; i++)
		out[after - 1 - i] = l->a[before + mid + i];
}

static Val make_func(Frame *f, Val defaults, Val kwdef, Code *c)
{
	Func *fn = new_obj(&t_func, sizeof(Func));
	fn->code = c;
	fn->name = c->name;
	fn->qual = c->qual;
	fn->defaults = defaults == None ? 0 : defaults;
	fn->kwdef = kwdef == None ? NULL : AS(Dict, kwdef);
	fn->globals = f->globals;
	fn->doc = c->doc;
	if (c->nfree) {
		fn->closure = gc_alloc(c->nfree * sizeof(Val));
		for (uint32_t i = 0; i < c->nfree; i++)
			fn->closure[i] = f->cells[c->freemap[i]];
	}
	return (Val)fn;
}

static Val make_class(Func *body, Str *name, int nbase, Val *base)
{
	Dict *d = AS(Dict, mk_dict());
	Val mod = dget(body->globals, "__name__");
	if (mod)
		dset(d, "__module__", mod);
	dset(d, "__qualname__", (Val)body->qual);
	Frame *f = frame_new(body->code, body->globals, d, false);
	if (body->code->ncell + body->code->nfree)
		make_cells(f, body->code, body->closure);
	Val cell = 0; // 方法里的super()用到的 __class__
	for (uint32_t i = 0; i < body->code->ncell; i++)
		if (seq(body->code->cellname[i]->s, "__class__"))
			cell = f->cells[i];
	f->entry = true;
	frame_enter(f);
	run(0);
	Val bases = mk_tuple(nbase);
	mcopy(AS(Tuple, bases)->a, base, nbase * sizeof(Val));
	Type *t = mk_type(name, bases, d);
	if (cell)
		AS(Cell, cell)->v = (Val)t;
	uint32_t pos = 0;
	Dict *snap = dict_copy(d, &t_dict);
	for (DEnt *e; dict_next(snap, &pos, &e);) {
		Val fn = find_special(e->v, "__set_name__");
		if (fn) {
			Val a[2] = {(Val)t, e->k};
			call(fn, 2, a, NULL);
		}
	}
	for (int i = 0; i < nbase; i++) {
		Val fn = type_lookup(AS(Type, base[i]), intern("__init_subclass__"));
		if (fn) {
			call1(IS(fn, K_CLASSM) ? AS(Wrap, fn)->fn : fn, (Val)t);
			break;
		}
	}
	return (Val)t;
}

static Val as_exception(Val v)
{
	if (IS(v, K_TYPE) && is_subtype(AS(Type, v), &e_BaseException))
		v = call0(v);
	if (!IS(v, K_EXC))
		raise(&e_TypeError, "exceptions must derive from BaseException");
	return v;
}

static void __attribute__((noreturn)) do_raise(Frame *f, int n, Val *a)
{
	if (n == 0) {
		Val h = 0;
		for (; f && !h; f = f->back)
			h = f->handled;
		if (!h)
			raise(&e_RuntimeError, "No active exception to reraise");
		G.reraise = true;
		throw(h);
	}
	Val e = as_exception(a[0]);
	if (n == 2) {
		AS(Exc, e)->cause = a[1] == None ? 0 : as_exception(a[1]);
		AS(Exc, e)->suppress = true;
	}
	throw_new(e);
}

static bool exc_match(Val e, Val t)
{
	if (IS(t, K_TUPLE)) {
		for (size_t i = 0; i < AS(Tuple, t)->n; i++)
			if (exc_match(e, AS(Tuple, t)->a[i]))
				return true;
		return false;
	}
	if (!IS(t, K_TYPE) || !is_subtype(AS(Type, t), &e_BaseException))
		raise(&e_TypeError, "catching classes that do not inherit from BaseException is not allowed");
	return exc_is(e, AS(Type, t));
}

static Val do_format(Val v, int conv, Val spec)
{
	if (conv == 'r' || conv == 'a')
		v = repr_of(v);
	else if (conv == 's')
		v = str_of(v);
	if (!spec || AS(Str, spec)->len == 0)
		return TYPE(v)->user && find_special(v, "__format__") ? format_value(v, intern("")) : str_of(v);
	return format_value(v, AS(Str, spec));
}

static void import_star(Frame *f, Val m)
{
	Dict *d = AS(Obj, m)->dict, *to = f->locals ? f->locals : f->globals;
	Val all = dget(d, "__all__");
	if (all) {
		Val it = get_iter(all), x;
		while (iter_next(it, &x))
			dict_set(to, x, get_attr(m, AS(Str, x)));
		return;
	}
	uint32_t pos = 0;
	for (DEnt *e; dict_next(d, &pos, &e);)
		if (STR(e->k)[0] != '_')
			dict_set(to, e->k, e->v);
}

/* yield from的一步: 返回真表示内层给出了一个值 (需要向外yield), 否则是最终结果 */
struct send_arg { Val it, v; };
static Val do_send(void *p)
{
	struct send_arg *a = p;
	return a->v == None ? call0(get_attr(a->it, intern("__next__"))) : call1(get_attr(a->it, intern("send")), a->v);
}

static bool delegate(Val it, Val send, Val *out)
{
	if (IS(it, K_GEN))
		return gen_resume(AS(Gen, it), send, out);
	if (!TYPE(it)->user && send == None) {
		if (iter_next(it, out))
			return true;
		*out = None;
		return false;
	}
	struct send_arg a = {it, send};
	if (protect(do_send, &a, out))
		return true;
	if (!exc_is(*out, &e_StopIteration))
		throw(*out);
	Tuple *t = AS(Tuple, AS(Exc, *out)->args);
	*out = t->n ? t->a[0] : None;
	return false;
}

/* ---------------- 主循环 ---------------- */

/* 从当前栈帧保存的位置开始执行, 直到标记为entry的栈帧返回或yield */
static Val exec(void)
{
	static const void *const labels[] = {
#define X(name, eff) &&L_##name,
		OP_LIST(X)
#undef X
	};
	Frame *f;
	uint32_t *pc, ins;
	Val *sp, *fast, *consts; // sp指向下一个空位
	Val v;

#define ARG (ins >> 8)
#define PUSH(x) (*sp++ = (x))
#define POP() (*--sp)
#define TOP sp[-1]
#define NEXT do { ins = *pc++; f->pc = pc; goto *labels[ins & 255]; } while (0)
#define CASE(name) L_##name
#define JUMP(t) (pc = f->code->op + (t))
#define POLL() do { if (__builtin_expect(interrupted, 0)) { interrupted = false; raise(&e_KeyboardInterrupt, ""); } } while (0)

load:
	f = G.frame;
	pc = f->pc;
	fast = f->fast;
	sp = STACK(f) + f->sp;
	consts = f->code->consts;
	NEXT;

	CASE(POP): sp--; NEXT;
	CASE(DUP): sp[0] = sp[-1]; sp++; NEXT;
	CASE(DUP2): sp[0] = sp[-2]; sp[1] = sp[-1]; sp += 2; NEXT;
	CASE(ROT2): v = sp[-1]; sp[-1] = sp[-2]; sp[-2] = v; NEXT;
	CASE(ROT3): v = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[-3]; sp[-3] = v; NEXT;
	CASE(CONST): PUSH(consts[ARG]); NEXT;
	CASE(LOAD_FAST):
		v = fast[ARG];
		if (__builtin_expect(!v, 0))
			unbound(f, f->code->fast[ARG], false);
		PUSH(v);
		NEXT;
	CASE(STORE_FAST): fast[ARG] = POP(); NEXT;
	CASE(DEL_FAST):
		if (!fast[ARG])
			unbound(f, f->code->fast[ARG], false);
		fast[ARG] = 0;
		NEXT;
	CASE(LOAD_CELL):
		v = AS(Cell, f->cells[ARG])->v;
		if (!v)
			unbound(f, f->code->cellname[ARG], ARG >= f->code->ncell);
		PUSH(v);
		NEXT;
	CASE(STORE_CELL): AS(Cell, f->cells[ARG])->v = POP(); NEXT;
	CASE(DEL_CELL): AS(Cell, f->cells[ARG])->v = 0; NEXT;
	CASE(LOAD_CLASSCELL):
		v = dict_get(f->locals, (Val)f->code->cellname[ARG]);
		if (!v)
			v = AS(Cell, f->cells[ARG])->v;
		if (!v)
			unbound(f, f->code->cellname[ARG], true);
		PUSH(v);
		NEXT;
	CASE(LOAD_GLOBAL): v = load_global(f, consts[ARG]); PUSH(v); NEXT;
	CASE(STORE_GLOBAL): dict_set(f->globals, consts[ARG], sp[-1]); sp--; NEXT;
	CASE(DEL_GLOBAL):
		if (!dict_del(f->globals, consts[ARG]))
			raise(&e_NameError, "name '%S' is not defined", consts[ARG]);
		NEXT;
	CASE(LOAD_NAME):
		v = f->locals ? dict_get(f->locals, consts[ARG]) : 0;
		if (!v)
			v = load_global(f, consts[ARG]);
		PUSH(v);
		NEXT;
	CASE(STORE_NAME): dict_set(f->locals ? f->locals : f->globals, consts[ARG], sp[-1]); sp--; NEXT;
	CASE(DEL_NAME):
		if (!dict_del(f->locals ? f->locals : f->globals, consts[ARG]))
			raise(&e_NameError, "name '%S' is not defined", consts[ARG]);
		NEXT;
	CASE(LOAD_ATTR): v = get_attr(TOP, AS(Str, consts[ARG])); TOP = v; NEXT;
	CASE(STORE_ATTR): set_attr(sp[-1], AS(Str, consts[ARG]), sp[-2]); sp -= 2; NEXT;
	CASE(DEL_ATTR): set_attr(sp[-1], AS(Str, consts[ARG]), 0); sp--; NEXT;
	CASE(LOAD_METHOD): {
		Val fn, self;
		get_method(TOP, AS(Str, consts[ARG]), &fn, &self);
		TOP = fn;
		PUSH(self);
		NEXT;
	}
	CASE(GETITEM):
		if (TYPE(sp[-2]) == &t_list && IS_SM(sp[-1])) {
			List *l = AS(List, sp[-2]);
			uint64_t i = SMV(sp[-1]);
			if (i < l->n) {
				sp--;
				TOP = l->a[i];
				NEXT;
			}
		}
		v = get_item(sp[-2], sp[-1]);
		sp--;
		TOP = v;
		NEXT;
	CASE(SETITEM): set_item(sp[-2], sp[-1], sp[-3]); sp -= 3; NEXT;
	CASE(DELITEM): set_item(sp[-2], sp[-1], 0); sp -= 2; NEXT;

	CASE(INPLACE):
	CASE(BINOP): {
		Val a = sp[-2], b = sp[-1];
		if (IS_SM(a) && IS_SM(b)) { // 小整数: 直接在标记过的表示上计算
			int64_t r;
			switch (ARG) {
			case B_ADD:
				if (!__builtin_add_overflow((int64_t)a, (int64_t)b - 1, &r)) { sp--; TOP = (Val)r; NEXT; }
				break;
			case B_SUB:
				if (!__builtin_sub_overflow((int64_t)a, (int64_t)b - 1, &r)) { sp--; TOP = (Val)r; NEXT; }
				break;
			case B_MUL:
				if (!__builtin_mul_overflow((int64_t)a - 1, (int64_t)b >> 1, &r)) { sp--; TOP = (Val)(r | 1); NEXT; }
				break;
			case B_AND: sp--; TOP = a & b; NEXT;
			case B_OR: sp--; TOP = a | b; NEXT;
			case B_XOR: sp--; TOP = (a ^ b) | 1; NEXT;
			case B_MOD: case B_FLOOR: {
				int64_t x = (int64_t)a >> 1, y = (int64_t)b >> 1;
				if (y > 0) {
					int64_t q = x / y, m = x % y;
					if (m < 0)
						m += y, q--;
					sp--;
					TOP = ARG == B_MOD ? SM(m) : SM(q);
					NEXT;
				}
				break;
			}
			case B_RSH:
				if ((int64_t)b >= 0) {
					int64_t n = (int64_t)b >> 1;
					sp--;
					TOP = SM(((int64_t)a >> 1) >> (n > 63 ? 63 : n));
					NEXT;
				}
				break;
			}
		} else if (!IS_SM(a) && !IS_SM(b) && AS(Obj, a)->type == &t_float && AS(Obj, b)->type == &t_float && ARG <= B_MUL) {
			double x = AS(Float, a)->v, y = AS(Float, b)->v;
			v = mk_float(ARG == B_ADD ? x + y : ARG == B_SUB ? x - y : x * y);
			sp--;
			TOP = v;
			NEXT;
		}
		v = binop(ARG, a, b, (ins & 255) == I_INPLACE);
		sp--;
		TOP = v;
		NEXT;
	}
	CASE(COMPARE): {
		Val a = sp[-2], b = sp[-1];
		if (IS_SM(a) && IS_SM(b) && ARG <= C_GE) {
			bool r;
			int64_t x = (int64_t)a, y = (int64_t)b;
			switch (ARG) {
			case C_LT: r = x < y; break;
			case C_LE: r = x <= y; break;
			case C_EQ: r = x == y; break;
			case C_NE: r = x != y; break;
			case C_GT: r = x > y; break;
			default: r = x >= y; break;
			}
			uint32_t o = *pc & 255;
			if (o == I_JMP_FALSE || o == I_JMP_TRUE) { // 比较之后马上跳转: 合并成一步
				sp -= 2;
				ins = *pc++;
				if (r == (o == I_JMP_TRUE)) {
					JUMP(ARG);
					POLL();
				}
				NEXT;
			}
			sp--;
			TOP = BOOL(r);
			NEXT;
		}
		v = compare(ARG, a, b);
		sp--;
		TOP = v;
		NEXT;
	}
	CASE(UNARY): v = unary(ARG, TOP); TOP = v; NEXT;
	CASE(JMP): JUMP(ARG); f->pc = pc; POLL(); NEXT;
	CASE(JMP_FALSE):
		v = POP();
		if (v == True)
			NEXT;
		if (v == False || !is_true(v))
			JUMP(ARG);
		NEXT;
	CASE(JMP_TRUE):
		v = POP();
		if (v == False)
			NEXT;
		if (v == True || is_true(v))
			JUMP(ARG);
		NEXT;
	CASE(JMP_FALSE_KEEP):
		if (!is_true(TOP))
			JUMP(ARG);
		else
			sp--;
		NEXT;
	CASE(JMP_TRUE_KEEP):
		if (is_true(TOP))
			JUMP(ARG);
		else
			sp--;
		NEXT;
	CASE(GETITER): v = get_iter(TOP); TOP = v; NEXT;
	CASE(FORITER):
		v = TOP;
		if (!IS_SM(v) && AS(Obj, v)->type == &t_iter ? AS(Iter, v)->next(AS(Iter, v), &v) : iter_next(v, &v)) {
			PUSH(v);
		} else {
			sp--;
			JUMP(ARG);
		}
		NEXT;

	CASE(LIST):
		v = mk_list(ARG);
		sp -= ARG;
		mcopy(AS(List, v)->a, sp, ARG * sizeof(Val));
		PUSH(v);
		NEXT;
	CASE(TUPLE):
		v = mk_tuple(ARG);
		sp -= ARG;
		mcopy(AS(Tuple, v)->a, sp, ARG * sizeof(Val));
		PUSH(v);
		NEXT;
	CASE(SET):
		v = mk_set(&t_set);
		for (uint32_t i = 0; i < ARG; i++)
			dict_set(AS(Dict, v), sp[-(int)ARG + (int)i], None);
		sp -= ARG;
		PUSH(v);
		NEXT;
	CASE(DICT):
		v = mk_dict();
		for (uint32_t i = 0; i < ARG; i++)
			dict_set(AS(Dict, v), sp[2 * ((int)i - (int)ARG)], sp[2 * ((int)i - (int)ARG) + 1]);
		sp -= 2 * ARG;
		PUSH(v);
		NEXT;
	CASE(APPEND): list_push(AS(List, sp[-2 - (int)ARG]), sp[-1]); sp--; NEXT;
	CASE(SETADD): dict_set(AS(Dict, sp[-2 - (int)ARG]), sp[-1], None); sp--; NEXT;
	CASE(MAPADD): dict_set(AS(Dict, sp[-3 - (int)ARG]), sp[-2], sp[-1]); sp -= 2; NEXT;
	CASE(EXTEND): {
		Val it = get_iter(sp[-1]);
		while (iter_next(it, &v))
			list_push(AS(List, sp[-2]), v);
		sp--;
		NEXT;
	}
	CASE(SETUPDATE): {
		Val it = get_iter(sp[-1]);
		while (iter_next(it, &v))
			dict_set(AS(Dict, sp[-2]), v, None);
		sp--;
		NEXT;
	}
	CASE(DICTUPDATE):
		if (ARG) {
			Dict *to = AS(Dict, sp[-2]), *more = AS(Dict, mk_dict());
			uint32_t pos = 0;
			dict_update(more, sp[-1]);
			for (DEnt *e; dict_next(more, &pos, &e);)
				if (dict_get(to, e->k))
					raise(&e_TypeError, "got multiple values for keyword argument '%S'", e->k);
			dict_update(to, (Val)more);
		} else {
			dict_update(AS(Dict, sp[-2]), sp[-1]);
		}
		sp--;
		NEXT;
	CASE(TOTUPLE): v = to_tuple(TOP); TOP = v; NEXT;
	CASE(SLICE): v = mk_slice(sp[-3], sp[-2], sp[-1]); sp -= 2; TOP = v; NEXT;

	{
		Val fn, self;
		int argc;
		CASE(CALL):
			argc = ARG;
			fn = sp[-argc - 1];
			self = 0;
			if (!IS_SM(fn) && KIND(fn) == K_BOUND)
				self = AS(Bound, fn)->self, fn = AS(Bound, fn)->fn;
			sp -= argc + 1; // sp现在指向函数, 结果放在这里
			f->sp = sp - STACK(f);
			goto do_call;
		CASE(CALL_METHOD):
			argc = ARG;
			fn = sp[-argc - 2];
			self = sp[-argc - 1];
			sp -= argc + 2;
			f->sp = sp - STACK(f);
			if (!IS_SM(fn) && KIND(fn) == K_FUNC) {
				Val g;
				Frame *n = prepare(AS(Func, fn), self, argc, sp + 2, NULL, &g);
				if (!n) {
					PUSH(g);
					NEXT;
				}
				POLL();
				frame_enter(n);
				goto load;
			}
			v = call_kw(fn, argc, sp + 2, NULL, self);
			PUSH(v);
			NEXT;
		do_call:
			if (!IS_SM(fn) && KIND(fn) == K_FUNC) {
				Val g;
				Frame *n = prepare(AS(Func, fn), self, argc, sp + 1, NULL, &g);
				if (!n) {
					PUSH(g);
					NEXT;
				}
				POLL();
				frame_enter(n);
				goto load;
			}
			v = call_kw(fn, argc, sp + 1, NULL, self);
			PUSH(v);
			NEXT;
	}
	CASE(CALL_KW): {
		Tuple *names = AS(Tuple, sp[-1]);
		int argc = ARG, npos = argc - (int)names->n;
		Dict *kw = AS(Dict, mk_dict());
		for (size_t i = 0; i < names->n; i++)
			dict_set(kw, names->a[i], sp[-1 - (int)names->n + (int)i]);
		v = call_kw(sp[-argc - 2], npos, sp - argc - 1, kw, 0);
		sp -= argc + 1;
		TOP = v;
		NEXT;
	}
	CASE(CALL_EX): {
		List *l = AS(List, sp[-2]);
		v = call_kw(sp[-3], l->n, l->a, AS(Dict, sp[-1]), 0);
		sp -= 2;
		TOP = v;
		NEXT;
	}
	CASE(FUNC): v = make_func(f, sp[-3], sp[-2], AS(Code, sp[-1])); sp -= 2; TOP = v; NEXT;
	CASE(CLASS): {
		int n = ARG;
		v = make_class(AS(Func, sp[-n - 2]), AS(Str, sp[-n - 1]), n, sp - n);
		sp -= n + 1;
		TOP = v;
		NEXT;
	}
	CASE(RETURN): {
		v = POP();
		bool entry = f->entry;
		if (f->gen)
			f->gen->running = false, f->gen->done = true, f->gen->f = NULL;
		frame_leave(f);
		if (entry) {
			G.yielded = false;
			return v;
		}
		f = G.frame;
		pc = f->pc;
		fast = f->fast;
		sp = STACK(f) + f->sp;
		consts = f->code->consts;
		PUSH(v);
		NEXT;
	}
	CASE(YIELD):
		v = POP();
		f->sp = sp - STACK(f);
	yield:
		f->gen->running = false;
		frame_leave(f);
		G.yielded = true;
		return v;
	CASE(YIELD_FROM): {
		Val r;
		v = POP();
		if (delegate(TOP, v, &r)) {
			f->sp = sp - STACK(f);
			f->pc = pc - 1; // 恢复时重新执行这条指令
			v = r;
			goto yield;
		}
		TOP = r;
		NEXT;
	}
	CASE(UNPACK): v = POP(); unpack(v, ARG, 0, false, sp); sp += ARG; NEXT;
	CASE(UNPACK_EX): v = POP(); unpack(v, ARG & 0xfff, ARG >> 12, true, sp); sp += (ARG & 0xfff) + (ARG >> 12) + 1; NEXT;

	CASE(TRY):
		if (f->nblock >= NBLOCK)
			raise(&e_RuntimeError, "too many statically nested blocks");
		f->block[f->nblock].pc = ARG;
		f->block[f->nblock++].sp = sp - STACK(f);
		NEXT;
	CASE(ENDTRY): f->nblock--; NEXT;
	CASE(EXC_BEGIN):
		fast[ARG] = f->handled ? f->handled : None;
		f->handled = fast[ARG + 1] = POP();
		NEXT;
	CASE(EXC_END): f->handled = fast[ARG] == None ? 0 : fast[ARG]; fast[ARG + 1] = 0; NEXT;
	CASE(EXC_MATCH): v = BOOL(exc_match(fast[ARG], TOP)); TOP = v; NEXT;
	CASE(RERAISE):
		v = fast[ARG + 1];
		f->handled = fast[ARG] == None ? 0 : fast[ARG];
		G.reraise = true;
		throw(v);
	CASE(RAISE): do_raise(f, ARG, sp - ARG);
	CASE(ASSERT):
		if (ARG)
			raise_val(&e_AssertionError, TOP);
		raise(&e_AssertionError, "");
	CASE(WITH_ENTER): {
		Val en = get_attr_opt(TOP, intern("__enter__")), ex = get_attr_opt(TOP, intern("__exit__"));
		if (!en || !ex)
			raise(&e_AttributeError, en ? "__exit__" : "__enter__");
		v = call0(en);
		fast[ARG] = ex;
		TOP = v;
		NEXT;
	}
	CASE(WITH_EXIT): {
		Val a[3] = {None, None, None};
		call(fast[ARG], 3, a, NULL);
		NEXT;
	}
	CASE(WITH_EXC): {
		Val e = fast[ARG], a[3] = {(Val)TYPE(e), e, None};
		v = call(fast[ARG + 1], 3, a, NULL);
		v = BOOL(is_true(v));
		PUSH(v);
		NEXT;
	}
	CASE(IMPORT): v = import_module(AS(Str, consts[ARG])); PUSH(v); NEXT;
	CASE(IMPORT_FROM):
		v = get_attr_opt(TOP, AS(Str, consts[ARG]));
		if (!v)
			raise(&e_ImportError, "cannot import name '%S' from '%s'", consts[ARG], AS(Module, TOP)->name->s);
		PUSH(v);
		NEXT;
	CASE(IMPORT_STAR): import_star(f, TOP); sp--; NEXT;
	CASE(FORMAT): {
		bool spec = ARG >> 8;
		v = do_format(sp[-1 - spec], ARG & 255, spec ? sp[-1] : 0);
		sp -= spec;
		TOP = v;
		NEXT;
	}
	CASE(JOIN): {
		Buf b = {0};
		for (int i = -(int)ARG; i < 0; i++)
			buf_str(&b, sp[i]);
		v = buf_val(&b);
		sp -= ARG;
		PUSH(v);
		NEXT;
	}
	CASE(PRINT_EXPR):
		v = POP();
		if (v != None) {
			dset(G.builtins, "_", v);
			v = repr_of(v);
			out_write(STR(v), AS(Str, v)->len);
			out_write("\n", 1);
		}
		NEXT;
}

/*
	把当前位置以下的一段C栈清零。异常落地之后, 下面马上又会调用exec(), 它的栈帧与刚刚放弃的那个重叠,
	没有初始化的位置还留着旧的对象指针; 回收器会保守地认为它们仍在使用 (内存用尽后就再也腾不出空间)
*/
static __attribute__((noinline)) void clear_dead_stack(void)
{
	volatile char buf[4096];
	mzero((void *)buf, sizeof(buf));
}

/* 执行当前栈帧; pending不为0时先在它停下的位置抛出这个异常 */
static __attribute__((noinline)) Val run(Val pending)
{
	Jump j;
	j.prev = G.jump;
	j.ftop = G.ftop;
	j.nactive = G.nactive;
	G.jump = &j;
	if (pending)
		G.exc = pending;
	if (__builtin_setjmp(j.buf) != 0 || pending) {
		pending = 0;
		Val e = G.exc;
		bool quiet = G.reraise;
		G.reraise = false;
		G.nactive = j.nactive;
		clear_dead_stack();
		for (;;) {
			Frame *f = G.frame;
			if (!quiet)
				add_traceback(AS(Exc, e), f);
			quiet = false;
			if (f->nblock > 0) {
				f->nblock--;
				f->sp = f->block[f->nblock].sp;
				STACK(f)[f->sp++] = e;
				/* 清掉弹出的操作数: 回收器扫描整个栈帧, 留着它们会让已经没用的对象 (可能很大) 无法回收 */
				for (int i = f->sp; i < f->code->nstack; i++)
					STACK(f)[i] = 0;
				f->pc = f->code->op + f->block[f->nblock].pc;
				G.ftop = f->gen ? j.ftop : (char *)(f->fast + f->code->nfast + f->code->nstack); // 放弃还没有进入的栈帧
				break;
			}
			bool entry = f->entry;
			if (f->gen) {
				f->gen->running = false, f->gen->done = true, f->gen->f = NULL;
				if (exc_is(e, &e_StopIteration)) { // 生成器里漏出的StopIteration会被误认为是正常结束
					Val n = mk_exc(&e_RuntimeError, mk_tuple(1));
					AS(Tuple, AS(Exc, n)->args)->a[0] = mk_str("generator raised StopIteration");
					AS(Exc, n)->cause = AS(Exc, n)->context = e;
					e = n;
				}
			}
			frame_leave(f);
			if (entry) {
				G.jump = j.prev;
				throw(e);
			}
		}
	}
	Val v = exec();
	G.jump = ((Jump *)G.jump)->prev;
	return v;
}

/* ---------------- 导入 ---------------- */

struct load_arg { Code *code; Dict *d; };
static Val do_load(void *p) { struct load_arg *a = p; return run_code(a->code, a->d, NULL); }

Val import_module(Str *name)
{
	Val m = dict_get(G.modules, (Val)name);
	if (m)
		return m;
	for (uint32_t i = name->len; i-- > 0;) // a.b: 先导入a, 再取属性b
		if (name->s[i] == '.') {
			m = get_attr_opt(import_module(intern_str(AS(Str, mk_strn(name->s, i)))), intern(name->s + i + 1));
			if (!m)
				raise(&e_ModuleNotFoundError, "No module named '%s'", name->s);
			return m;
		}
	m = builtin_module(name);
	if (m) {
		dict_set(G.modules, (Val)name, m);
		return m;
	}
	Val it = get_iter(G.path), dir;
	while (iter_next(it, &dir)) {
		Buf b = {0};
		buf_str(&b, dir);
		if (b.n)
			buf_putc(&b, '/');
		buf_fmt(&b, "%s.py", name->s);
		Val path = buf_val(&b);
		size_t n;
		char *src = os_read_file(STR(path), &n);
		if (!src)
			continue;
		Module *mod = new_obj(&t_module, sizeof(Module));
		mod->name = name;
		mod->o.dict = AS(Dict, mk_dict());
		dset(mod->o.dict, "__name__", (Val)name);
		dset(mod->o.dict, "__file__", path);
		dict_set(G.modules, (Val)name, (Val)mod);
		struct load_arg a = {NULL, mod->o.dict};
		Val e;
		a.code = compile(parse(src, n, AS(Str, path), false), AS(Str, path), 'x');
		if (!protect(do_load, &a, &e)) {
			dict_del(G.modules, (Val)name);
			throw(e);
		}
		return (Val)mod;
	}
	raise(&e_ModuleNotFoundError, "No module named '%s'", name->s);
}
