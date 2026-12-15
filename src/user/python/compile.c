/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	编译: 语法树 -> 字节码, 分两遍
	  第一遍 (visit, analyze) 找出每个作用域里有哪些名字, 决定每个名字是局部变量、单元变量还是全局变量
	  第二遍 (stmt, expr) 生成指令
	局部变量在编译时编号, 运行时按编号存取; 被内层函数引用的变量放在单元 (Cell) 里, 内外两层共用
*/
#include "ast.h"
#include "op.h"

/* ---------------- 第一遍: 作用域 ---------------- */

enum { S_BOUND = 1, S_PARAM = 2, S_GLOBAL = 4, S_NONLOCAL = 8, S_CELL = 16, S_FREE = 32, S_SHIFT = 8 };
enum { SC_MODULE, SC_FUNC, SC_CLASS };

typedef struct Scope {
	int kind;
	bool comp, generator;      // comp: 推导式
	struct Scope *up;
	struct Scope **sub;
	int nsub, csub;
	Dict *sym;                 // 名字 -> 标志
	Str *cls;                  // 所在的类, 用来改写 __x 形式的私有名字
	int ncell, nfree;
	Str **cellname;            // 先是自己的单元变量, 然后是外层的
} Scope;

static Str *cur_file;

static Scope *scope_new(int kind, Scope *up)
{
	Scope *s = gc_alloc(sizeof(Scope));
	s->kind = kind;
	s->up = up;
	s->sym = AS(Dict, mk_dict());
	if (up) {
		s->cls = up->cls;
		if (up->nsub >= up->csub) {
			up->csub = up->csub * 2 + 4;
			Scope **n = gc_alloc(up->csub * sizeof(Scope *));
			mcopy(n, up->sub, up->nsub * sizeof(Scope *));
			up->sub = n;
		}
		up->sub[up->nsub++] = s;
	}
	return s;
}

/* 类里的 __x 改写成 _类名__x */
static Val mangle(Scope *s, Val name)
{
	Str *n = AS(Str, name);
	if (!s->cls || n->len < 3 || n->s[0] != '_' || n->s[1] != '_' || (n->s[n->len - 1] == '_' && n->s[n->len - 2] == '_'))
		return name;
	const char *c = s->cls->s;
	while (*c == '_')
		c++;
	if (!*c)
		return name;
	Buf b = {0};
	buf_fmt(&b, "_%s%S", c, name);
	return (Val)intern_str(AS(Str, buf_val(&b)));
}

static int sym_get(Scope *s, Val name)
{
	Val v = dict_get(s->sym, name);
	return v ? (int)SMV(v) : 0;
}

static void sym_add(Scope *s, Val name, int flag)
{
	name = mangle(s, name);
	dict_set(s->sym, name, SM(sym_get(s, name) | flag));
}

static void visit(Node *n, Scope *s);

static void visit_all(Nodes *l, Scope *s)
{
	for (int i = 0; i < l->n; i++)
		visit(l->p[i], s);
}

static void bind_target(Node *n, Scope *s)
{
	switch (n->kind) {
	case N_NAME: sym_add(s, n->v, S_BOUND); break;
	case N_TUPLE: case N_LIST:
		for (int i = 0; i < n->list.n; i++)
			bind_target(n->list.p[i], s);
		break;
	case N_STAR: bind_target(n->a, s); break;
	case N_ATTR: case N_INDEX: visit(n, s); break;
	default: syntax_error(cur_file, n->line, n->kind == N_CONST ? "cannot assign to literal" : n->kind == N_CALL ?
		"cannot assign to function call" : "cannot assign to expression");
	}
}

static void visit_func(Node *n, Scope *s)
{
	for (int i = 0; i < n->params.n; i++)
		visit(n->params.p[i]->a, s);
	Scope *f = n->scope = scope_new(SC_FUNC, s);
	for (int i = 0; i < n->params.n; i++)
		sym_add(f, n->params.p[i]->v, S_BOUND | S_PARAM);
	if (n->kind == N_LAMBDA)
		visit(n->a, f);
	else
		visit_all(&n->list, f);
}

static void visit_comp(Node *n, Scope *s)
{
	Scope *f = n->scope = scope_new(SC_FUNC, s);
	f->comp = true;
	f->generator = n->kind == N_GENEXP;
	for (int i = 0; i < n->list.n; i++) {
		Node *c = n->list.p[i];
		visit(c->b, i == 0 ? s : f); // 最外层的可迭代对象在外面求值
		bind_target(c->a, f);
		visit_all(&c->list, f);
	}
	visit(n->a, f);
	visit(n->b, f);
}

static void visit(Node *n, Scope *s)
{
	if (!n)
		return;
	switch (n->kind) {
	case N_NAME:
		sym_add(s, n->v, 0);
		if (s->kind == SC_FUNC && seq(STR(n->v), "super")) // super()要用到所在的类
			sym_add(s, (Val)lit("__class__"), 0);
		return;
	case N_DEF:
		visit_all(&n->deco, s);
		sym_add(s, n->v, S_BOUND);
		visit_func(n, s);
		return;
	case N_LAMBDA: visit_func(n, s); return;
	case N_CLASS:
		visit_all(&n->deco, s);
		visit_all(&n->params, s);
		sym_add(s, n->v, S_BOUND);
		n->scope = scope_new(SC_CLASS, s);
		n->scope->cls = AS(Str, n->v);
		visit_all(&n->list, n->scope);
		return;
	case N_LISTCOMP: case N_SETCOMP: case N_DICTCOMP: case N_GENEXP: visit_comp(n, s); return;
	case N_WALRUS: {
		visit(n->b, s);
		Scope *t = s;
		while (t->comp) // 推导式里的 := 绑定到外面的作用域
			t = t->up;
		if (t != s) {
			bool global = t->kind != SC_FUNC || (sym_get(t, mangle(t, n->a->v)) & S_GLOBAL);
			for (Scope *q = s; q != t; q = q->up)
				sym_add(q, n->a->v, global ? S_GLOBAL : S_NONLOCAL);
		}
		sym_add(t, n->a->v, S_BOUND);
		return;
	}
	case N_YIELD: case N_YIELDFROM:
		if (s->kind != SC_FUNC || s->comp)
			syntax_error(cur_file, n->line, "'yield' outside function");
		s->generator = true;
		break;
	case N_RETURN:
		if (s->kind != SC_FUNC)
			syntax_error(cur_file, n->line, "'return' outside function");
		break;
	case N_ASSIGN:
		visit(n->a, s);
		for (int i = 0; i < n->list.n; i++)
			bind_target(n->list.p[i], s);
		return;
	case N_AUG:
		if (n->a->kind != N_NAME && n->a->kind != N_ATTR && n->a->kind != N_INDEX)
			syntax_error(cur_file, n->line, "illegal expression for augmented assignment");
		bind_target(n->a, s);
		visit(n->b, s);
		return;
	case N_ANN:
		bind_target(n->a, s);
		visit(n->b, s);
		return;
	case N_DEL:
		for (int i = 0; i < n->list.n; i++)
			bind_target(n->list.p[i], s);
		return;
	case N_FOR:
		bind_target(n->a, s);
		visit(n->b, s);
		visit_all(&n->list, s);
		visit_all(&n->orelse, s);
		return;
	case N_WITH:
		visit(n->a, s);
		if (n->b)
			bind_target(n->b, s);
		visit_all(&n->list, s);
		return;
	case N_HANDLER:
		visit(n->a, s);
		if (n->v)
			sym_add(s, n->v, S_BOUND);
		visit_all(&n->list, s);
		return;
	case N_GLOBAL: case N_NONLOCAL:
		for (int i = 0; i < n->list.n; i++) {
			Val v = n->list.p[i]->v;
			const char *w = n->kind == N_GLOBAL ? "global" : "nonlocal";
			int f = sym_get(s, mangle(s, v));
			if (f & S_PARAM)
				syntax_error(cur_file, n->line, "name '%S' is parameter and %s", v, w);
			if (f & S_BOUND)
				syntax_error(cur_file, n->line, "name '%S' is assigned to before %s declaration", v, w);
			if (s->kind == SC_MODULE && n->kind == N_NONLOCAL)
				syntax_error(cur_file, n->line, "nonlocal declaration not allowed at module level");
			sym_add(s, v, n->kind == N_GLOBAL ? S_GLOBAL : S_NONLOCAL);
		}
		return;
	case N_IMPORT:
		for (int i = 0; i < n->list.n; i++) {
			Node *a = n->list.p[i];
			if (a->v2) {
				sym_add(s, a->v2, S_BOUND);
				continue;
			}
			uint32_t k = 0;
			while (k < AS(Str, a->v)->len && STR(a->v)[k] != '.')
				k++;
			sym_add(s, (Val)intern_str(AS(Str, mk_strn(STR(a->v), k))), S_BOUND);
		}
		return;
	case N_FROM:
		for (int i = 0; i < n->list.n; i++)
			sym_add(s, n->list.p[i]->v2 ? n->list.p[i]->v2 : n->list.p[i]->v, S_BOUND);
		return;
	default: break;
	}
	visit(n->a, s);
	visit(n->b, s);
	visit(n->c, s);
	visit_all(&n->list, s);
	visit_all(&n->handlers, s);
	visit_all(&n->orelse, s);
	visit_all(&n->final, s);
}

/* 在这一层没有绑定的名字: 向外找绑定了它的函数, 路过的作用域都要把单元传进来 */
static void analyze(Scope *s)
{
	Val cls = (Val)lit("__class__");
	uint32_t pos = 0;
	for (DEnt *e; dict_next(s->sym, &pos, &e);) {
		int f = (int)SMV(e->v);
		if ((f & (S_GLOBAL | S_FREE)) || ((f & S_BOUND) && !(f & S_NONLOCAL)) || s->kind == SC_MODULE)
			continue;
		Scope *p = s->up;
		bool found = false;
		for (; p; p = p->up) {
			int g = sym_get(p, e->k);
			if (p->kind == SC_CLASS && e->k == cls) {
				found = true;
				break;
			}
			if (p->kind != SC_FUNC)
				continue;
			if (g & S_GLOBAL)
				break;
			if ((g & S_BOUND) && !(g & S_NONLOCAL)) {
				found = true;
				break;
			}
		}
		if (!found) {
			if ((f & S_NONLOCAL) && !s->comp)
				syntax_error(cur_file, 0, "no binding for nonlocal '%S' found", e->k);
			continue;
		}
		dict_set(p->sym, e->k, SM(sym_get(p, e->k) | S_CELL));
		e->v = SM(f | S_FREE);
		for (Scope *q = s->up; q != p; q = q->up)
			dict_set(q->sym, e->k, SM(sym_get(q, e->k) | S_FREE));
	}
	for (int i = 0; i < s->nsub; i++)
		analyze(s->sub[i]);
}

/* 给单元变量编号 (编号存在标志的高位) */
static void number_cells(Scope *s)
{
	DEnt *e;
	uint32_t n = 0;
	for (uint32_t pos = 0; dict_next(s->sym, &pos, &e);) {
		s->ncell += (SMV(e->v) & S_CELL) != 0;
		s->nfree += (SMV(e->v) & (S_CELL | S_FREE)) == S_FREE;
	}
	s->cellname = gc_alloc((s->ncell + s->nfree + 1) * sizeof(Str *));
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t pos = 0; dict_next(s->sym, &pos, &e);) {
			int f = (int)SMV(e->v);
			if (pass == 0 ? !(f & S_CELL) : (f & (S_CELL | S_FREE)) != S_FREE)
				continue;
			s->cellname[n] = AS(Str, e->k);
			e->v = SM(f | (int)(n++ << S_SHIFT));
		}
	for (int i = 0; i < s->nsub; i++)
		number_cells(s->sub[i]);
}

/* ---------------- 第二遍: 生成指令 ---------------- */

/* 跳转目标; 还没有确定位置时, 引用它的各条跳转指令用操作数串成链表 */
typedef struct Label { int pos, head; } Label; // 初始化为 {-1, 0}
#define LABEL {-1, 0}

/* 语句的嵌套: return、break、continue离开时要依次撤销 */
enum { X_LOOP, X_FOR, X_TRY, X_FINALLY, X_HANDLER, X_FINBODY, X_WITH };
typedef struct Ctx {
	int kind, slot;
	Label *brk, *cont;
	Nodes *final;
	Val name;
} Ctx;

typedef struct C {
	struct C *up;
	Scope *s;
	uint32_t *op, *line;
	int n, cap, curline;
	List *consts;
	Dict *fast;                // 名字 -> 编号
	List *fastname;
	Ctx ctx[40];
	int nctx;
	bool show;                 // 交互模式
} C;

static void expr(C *c, Node *n);
static void body(C *c, Nodes *l);

static int emit(C *c, int op, int64_t arg)
{
	if (c->n >= c->cap) {
		int cap = c->cap * 2 + 32;
		uint32_t *a = gc_atomic(cap * 4), *b = gc_atomic(cap * 4);
		mcopy(a, c->op, c->n * 4);
		mcopy(b, c->line, c->n * 4);
		c->op = a, c->line = b, c->cap = cap;
	}
	if (arg < 0 || arg >= 1 << 24)
		syntax_error(cur_file, c->curline, "code too large");
	c->op[c->n] = (uint32_t)op | (uint32_t)arg << 8;
	c->line[c->n] = c->curline;
	return c->n++;
}

static void jump(C *c, int op, Label *l)
{
	if (l->pos >= 0) {
		emit(c, op, l->pos);
		return;
	}
	int at = emit(c, op, l->head);
	l->head = at + 1;
}

static void bind(C *c, Label *l)
{
	l->pos = c->n;
	for (int h = l->head; h;) {
		int next = c->op[h - 1] >> 8;
		c->op[h - 1] = (c->op[h - 1] & 255) | (uint32_t)c->n << 8;
		h = next;
	}
}

static int konst(C *c, Val v)
{
	List *l = c->consts;
	for (size_t i = l->n; i-- > 0 && l->n - i < 200;)
		if (l->a[i] == v)
			return i;
	list_push(l, v);
	return l->n - 1;
}

static void load_const(C *c, Val v) { emit(c, I_CONST, konst(c, v)); }

static int new_fast(C *c, Val name)
{
	list_push(c->fastname, name);
	return c->fastname->n - 1;
}

/* n个相邻的临时变量 */
static int temp(C *c, int n)
{
	int r = new_fast(c, 0);
	while (--n > 0)
		new_fast(c, 0);
	return r;
}

enum { LOAD, STORE, DEL };

static void name_op(C *c, Val name, int what)
{
	static const uint8_t ops[][3] = {
		{I_LOAD_FAST, I_STORE_FAST, I_DEL_FAST}, {I_LOAD_CELL, I_STORE_CELL, I_DEL_CELL},
		{I_LOAD_GLOBAL, I_STORE_GLOBAL, I_DEL_GLOBAL}, {I_LOAD_NAME, I_STORE_NAME, I_DEL_NAME},
	};
	name = mangle(c->s, name);
	int f = sym_get(c->s, name), idx = f >> S_SHIFT;
	if (f & S_GLOBAL)
		emit(c, ops[2][what], konst(c, name));
	else if (c->s->kind != SC_FUNC && (f & S_BOUND) && !(f & S_NONLOCAL))
		emit(c, ops[3][what], konst(c, name));
	else if (c->s->kind == SC_CLASS && (f & S_FREE) && what == LOAD)
		emit(c, I_LOAD_CLASSCELL, idx);
	else if ((f & (S_FREE | S_CELL)) && c->s->kind != SC_MODULE && !(c->s->kind == SC_CLASS && !(f & S_FREE)))
		emit(c, ops[1][what], idx);
	else if (c->s->kind == SC_FUNC && (f & S_BOUND)) {
		Val i = dict_get(c->fast, name);
		if (!i)
			dict_set(c->fast, name, i = SM(new_fast(c, name)));
		emit(c, ops[0][what], SMV(i));
	} else
		emit(c, ops[c->s->kind == SC_FUNC ? 2 : 3][what], konst(c, name));
}

static void target(C *c, Node *n, int what) // 栈顶是要存入的值 (what为STORE)
{
	switch (n->kind) {
	case N_NAME: name_op(c, n->v, what); break;
	case N_ATTR:
		expr(c, n->a);
		c->curline = n->line;
		emit(c, what == STORE ? I_STORE_ATTR : I_DEL_ATTR, konst(c, mangle(c->s, n->v)));
		break;
	case N_INDEX:
		expr(c, n->a);
		expr(c, n->b);
		c->curline = n->line;
		emit(c, what == STORE ? I_SETITEM : I_DELITEM, 0);
		break;
	case N_TUPLE: case N_LIST: {
		if (what == DEL) {
			for (int i = 0; i < n->list.n; i++)
				target(c, n->list.p[i], DEL);
			break;
		}
		int star = -1;
		for (int i = 0; i < n->list.n; i++)
			if (n->list.p[i]->kind == N_STAR) {
				if (star >= 0)
					syntax_error(cur_file, n->line, "multiple starred expressions in assignment");
				star = i;
			}
		if (star < 0)
			emit(c, I_UNPACK, n->list.n);
		else
			emit(c, I_UNPACK_EX, star | (n->list.n - star - 1) << 12);
		for (int i = 0; i < n->list.n; i++)
			target(c, i == star ? n->list.p[i]->a : n->list.p[i], STORE);
		break;
	}
	case N_STAR: syntax_error(cur_file, n->line, "starred assignment target must be in a list or tuple");
	default: syntax_error(cur_file, n->line, "cannot assign to expression");
	}
}

/* 条件为jump_on时跳转到l, 否则继续往下 */
static void cond(C *c, Node *n, bool jump_on, Label *l)
{
	if (n->kind == N_UN && n->op == '!') {
		cond(c, n->a, !jump_on, l);
		return;
	}
	if (n->kind == N_AND || n->kind == N_OR) {
		bool early = n->kind == N_OR; // 某一项是这个值时整个表达式就确定了
		Label skip = LABEL;
		for (int i = 0; i < n->list.n - 1; i++)
			cond(c, n->list.p[i], early, early == jump_on ? l : &skip);
		cond(c, n->list.p[n->list.n - 1], jump_on, l);
		bind(c, &skip);
		return;
	}
	if (n->kind == N_CONST) {
		if (is_true(n->v) == jump_on)
			jump(c, I_JMP, l);
		return;
	}
	expr(c, n);
	jump(c, jump_on ? I_JMP_TRUE : I_JMP_FALSE, l);
}

/* ---------------- 函数 ---------------- */

static int effect(uint32_t ins)
{
	int n = (int)(ins >> 8);
	(void)n;
	switch (ins & 255) {
#define X(name, eff) case I_##name: return eff;
	OP_LIST(X)
#undef X
	}
	return 0;
}

/* 沿着所有执行路径求栈的最大高度 */
static int stack_size(C *c)
{
	int *depth = gc_atomic((c->n + 1) * sizeof(int)), *todo = gc_atomic((2 * c->n + 2) * sizeof(int));
	int nt = 0, max = 0;
	for (int i = 0; i <= c->n; i++)
		depth[i] = -1;
	depth[0] = 0;
	todo[nt++] = 0;
	while (nt > 0) {
		int i = todo[--nt];
		uint32_t ins = c->op[i], o = ins & 255, t = ins >> 8;
		int d = depth[i], out = d + effect(ins);
		if (out < 0)
			os_abort("compiler: stack underflow");
		if (d + 2 > max)
			max = d + 2;
		if (out > max)
			max = out;
		int to = -1, td = 0;
		switch (o) {
		case I_JMP: case I_JMP_FALSE: case I_JMP_TRUE: to = t, td = out; break;
		case I_JMP_FALSE_KEEP: case I_JMP_TRUE_KEEP: to = t, td = d; break;
		case I_FORITER: to = t, td = d - 1; break;
		case I_TRY: to = t, td = d + 1; break;
		}
		if (to >= 0 && depth[to] < 0)
			depth[to] = td, todo[nt++] = to;
		if (o == I_JMP || o == I_RETURN || o == I_RERAISE || o == I_RAISE || o == I_ASSERT)
			continue;
		if (depth[i + 1] < 0)
			depth[i + 1] = out, todo[nt++] = i + 1;
	}
	return max + 1;
}

static Code *finish(C *c, const char *name)
{
	Code *k = gc_alloc(sizeof(Code));
	k->op = c->op, k->line = c->line, k->nop = c->n;
	k->consts = c->consts->a, k->nconst = c->consts->n;
	k->name = intern(name);
	k->qual = k->name;
	k->file = cur_file;
	k->fast = (Str **)c->fastname->a, k->nfast = c->fastname->n;
	k->nstack = stack_size(c);
	k->ncell = c->s->ncell, k->nfree = c->s->nfree, k->cellname = c->s->cellname;
	k->generator = c->s->generator;
	k->doc = None;
	if (k->ncell) {
		k->cellparam = gc_atomic(k->ncell * sizeof(int));
		for (uint32_t i = 0; i < k->ncell; i++) {
			Val f = (sym_get(c->s, (Val)k->cellname[i]) & S_PARAM) ? dict_get(c->fast, (Val)k->cellname[i]) : 0;
			k->cellparam[i] = f ? (int)SMV(f) : -1;
		}
	}
	return k;
}

static void sub_init(C *c, C *up, Scope *s)
{
	mzero(c, sizeof(*c));
	c->up = up;
	c->s = s;
	c->curline = up ? up->curline : 1;
	c->consts = AS(List, mk_list(0));
	c->fast = AS(Dict, mk_dict());
	c->fastname = AS(List, mk_list(0));
}

/* 嵌套函数的全名: 外层.<locals>.名字 */
static Str *qualname(C *up, const char *name)
{
	Buf b = {0};
	Scope *s = up->s;
	if (s->kind == SC_MODULE)
		return intern(name);
	extern Str *py_scope_name(Scope *s);
	buf_fmt(&b, s->kind == SC_CLASS ? "%s.%s" : "%s.<locals>.%s", py_scope_name(s)->s, name);
	return intern_str(AS(Str, buf_val(&b)));
}

static Dict *scope_names; // 作用域的全名, 键是地址
Str *py_scope_name(Scope *s)
{
	Val v = dict_get(scope_names, SM((intptr_t)s));
	return v ? AS(Str, v) : lit("?");
}

/* 把编译好的代码变成函数对象: 栈上已经有默认值 */
static void make_func(C *c, Code *k, Str *qual)
{
	k->qual = qual;
	k->freemap = gc_atomic((k->nfree + 1) * sizeof(int));
	for (uint32_t i = 0; i < k->nfree; i++)
		k->freemap[i] = sym_get(c->s, (Val)k->cellname[k->ncell + i]) >> S_SHIFT;
	list_push(c->consts, (Val)k);
	emit(c, I_CONST, c->consts->n - 1);
	emit(c, I_FUNC, 0);
}

static bool is_doc(Nodes *l) { return l->n && l->p[0]->kind == N_EXPR && l->p[0]->a->kind == N_CONST && IS(l->p[0]->a->v, K_STR); }

static void function(C *c, Node *n)
{
	int ndef = 0, nkw = 0;
	for (int i = 0; i < n->params.n; i++) {
		Node *p = n->params.p[i];
		if (p->a && p->op != P_KWONLY)
			expr(c, p->a), ndef++;
	}
	if (ndef)
		emit(c, I_TUPLE, ndef);
	else
		load_const(c, None);
	for (int i = 0; i < n->params.n; i++) {
		Node *p = n->params.p[i];
		if (p->a && p->op == P_KWONLY)
			load_const(c, p->v), expr(c, p->a), nkw++;
	}
	if (nkw)
		emit(c, I_DICT, nkw);
	else
		load_const(c, None);

	C f;
	sub_init(&f, c, n->scope);
	const char *name = n->kind == N_LAMBDA ? "<lambda>" : STR(n->v);
	Str *qual = qualname(c, name);
	dict_set(scope_names, SM((intptr_t)n->scope), (Val)qual);
	/* 参数的编号: 普通参数, 仅限关键字的参数, *args, **kwargs */
	uint32_t np = 0, npos = 0, nko = 0;
	bool va = false, vk = false;
	static const int order[] = {P_POSONLY, P_NORMAL, P_KWONLY, P_VARARGS, P_VARKW};
	for (int o = 0; o < 5; o++)
		for (int i = 0; i < n->params.n; i++) {
			Node *p = n->params.p[i];
			if (p->op != order[o])
				continue;
			Val pn = mangle(n->scope, p->v);
			dict_set(f.fast, pn, SM(new_fast(&f, pn)));
			switch (p->op) {
			case P_POSONLY: npos++; np++; break;
			case P_NORMAL: np++; break;
			case P_KWONLY: nko++; break;
			case P_VARARGS: va = true; break;
			case P_VARKW: vk = true; break;
			}
		}
	if (n->kind == N_LAMBDA) {
		f.curline = n->line;
		expr(&f, n->a);
		emit(&f, I_RETURN, 0);
	} else {
		body(&f, &n->list);
		load_const(&f, None);
		emit(&f, I_RETURN, 0);
	}
	Code *k = finish(&f, name);
	k->nparam = np, k->nposonly = npos, k->nkwonly = nko, k->varargs = va, k->varkw = vk;
	if (n->kind == N_DEF && is_doc(&n->list))
		k->doc = n->list.p[0]->a->v;
	make_func(c, k, qual);
}

static void comp_loop(C *c, Node *n, int i)
{
	int nfor = n->list.n;
	if (i == nfor) {
		switch (n->kind) {
		case N_LISTCOMP: expr(c, n->a); emit(c, I_APPEND, nfor); break;
		case N_SETCOMP: expr(c, n->a); emit(c, I_SETADD, nfor); break;
		case N_DICTCOMP: expr(c, n->a); expr(c, n->b); emit(c, I_MAPADD, nfor); break;
		default: expr(c, n->a); emit(c, I_YIELD, 0); emit(c, I_POP, 0); break;
		}
		return;
	}
	Node *f = n->list.p[i];
	Label top = LABEL, end = LABEL;
	if (i == 0) {
		emit(c, I_LOAD_FAST, 0);
	} else {
		expr(c, f->b);
		emit(c, I_GETITER, 0);
	}
	bind(c, &top);
	jump(c, I_FORITER, &end);
	target(c, f->a, STORE);
	for (int j = 0; j < f->list.n; j++)
		cond(c, f->list.p[j], false, &top);
	comp_loop(c, n, i + 1);
	jump(c, I_JMP, &top);
	bind(c, &end);
}

static void comprehension(C *c, Node *n)
{
	static const char *const names[] = {"<listcomp>", "<setcomp>", "<dictcomp>", "<genexpr>"};
	static const int ops[] = {I_LIST, I_SET, I_DICT};
	int kind = n->kind - N_LISTCOMP;
	load_const(c, None);
	load_const(c, None);
	C f;
	sub_init(&f, c, n->scope);
	f.curline = n->line;
	Str *qual = qualname(c, names[kind]);
	dict_set(scope_names, SM((intptr_t)n->scope), (Val)qual);
	new_fast(&f, (Val)lit(".0"));
	if (n->kind != N_GENEXP)
		emit(&f, ops[kind], 0);
	comp_loop(&f, n, 0);
	if (n->kind == N_GENEXP)
		load_const(&f, None);
	emit(&f, I_RETURN, 0);
	Code *k = finish(&f, names[kind]);
	k->nparam = 1;
	make_func(c, k, qual);
	expr(c, n->list.p[0]->b);
	emit(c, I_GETITER, 0);
	emit(c, I_CALL, 1);
}

static bool has_ann(Nodes *l)
{
	for (int i = 0; i < l->n; i++)
		if (l->p[i]->kind == N_ANN)
			return true;
	return false;
}

static void class_def(C *c, Node *n)
{
	load_const(c, None);
	load_const(c, None);
	C f;
	sub_init(&f, c, n->scope);
	f.curline = n->line;
	Str *qual = qualname(c, STR(n->v));
	dict_set(scope_names, SM((intptr_t)n->scope), (Val)qual);
	if (is_doc(&n->list)) {
		load_const(&f, n->list.p[0]->a->v);
		emit(&f, I_STORE_NAME, konst(&f, (Val)lit("__doc__")));
	}
	if (has_ann(&n->list)) {
		emit(&f, I_DICT, 0);
		emit(&f, I_STORE_NAME, konst(&f, (Val)lit("__annotations__")));
	}
	body(&f, &n->list);
	load_const(&f, None);
	emit(&f, I_RETURN, 0);
	Code *k = finish(&f, STR(n->v));
	make_func(c, k, qual);
	load_const(c, n->v);
	int nb = 0;
	for (int i = 0; i < n->params.n; i++) {
		Node *a = n->params.p[i];
		if (a->kind == N_KW || a->kind == N_STAR || a->kind == N_DSTAR) {
			if (a->kind == N_KW && a->a->kind == N_NAME && seq(STR(a->a->v), "ABCMeta"))
				continue;
			syntax_error(cur_file, a->line, "class keyword arguments are not supported");
		}
		expr(c, a);
		nb++;
	}
	emit(c, I_CLASS, nb);
}

/* ---------------- 表达式 ---------------- */

static bool has_star(Nodes *l)
{
	for (int i = 0; i < l->n; i++)
		if (l->p[i]->kind == N_STAR || l->p[i]->kind == N_DSTAR)
			return true;
	return false;
}

/* 含有 *x 的列表、元组、集合: 先建空的, 再逐个加入 */
static void star_list(C *c, Nodes *l, int make, int add, int extend)
{
	emit(c, make, 0);
	for (int i = 0; i < l->n; i++) {
		Node *e = l->p[i];
		if (e->kind == N_KW || e->kind == N_DSTAR)
			continue;
		expr(c, e->kind == N_STAR ? e->a : e);
		emit(c, e->kind == N_STAR ? extend : add, 0);
	}
}

static void call_expr(C *c, Node *n)
{
	Nodes *l = &n->list;
	if (has_star(l)) {
		expr(c, n->a);
		star_list(c, l, I_LIST, I_APPEND, I_EXTEND);
		emit(c, I_DICT, 0);
		for (int i = 0; i < l->n; i++) {
			Node *e = l->p[i];
			if (e->kind == N_DSTAR) {
				expr(c, e->a);
				emit(c, I_DICTUPDATE, 1);
			} else if (e->kind == N_KW) {
				load_const(c, e->v);
				expr(c, e->a);
				emit(c, I_MAPADD, 0);
			}
		}
		c->curline = n->line;
		emit(c, I_CALL_EX, 0);
		return;
	}
	int nkw = 0;
	for (int i = 0; i < l->n; i++)
		nkw += l->p[i]->kind == N_KW;
	if (nkw) {
		expr(c, n->a);
		Val names = mk_tuple(nkw);
		for (int i = 0, k = 0; i < l->n; i++) {
			Node *e = l->p[i];
			if (e->kind == N_KW) {
				for (int j = 0; j < k; j++)
					if (AS(Tuple, names)->a[j] == e->v)
						syntax_error(cur_file, e->line, "keyword argument repeated: %S", e->v);
				AS(Tuple, names)->a[k++] = e->v;
			}
			expr(c, e->kind == N_KW ? e->a : e);
		}
		list_push(c->consts, names);
		emit(c, I_CONST, c->consts->n - 1);
		c->curline = n->line;
		emit(c, I_CALL_KW, l->n);
		return;
	}
	if (n->a->kind == N_ATTR) {
		expr(c, n->a->a);
		c->curline = n->a->line;
		emit(c, I_LOAD_METHOD, konst(c, mangle(c->s, n->a->v)));
		for (int i = 0; i < l->n; i++)
			expr(c, l->p[i]);
		c->curline = n->line;
		emit(c, I_CALL_METHOD, l->n);
		return;
	}
	expr(c, n->a);
	if (n->a->kind == N_NAME && l->n == 0 && seq(STR(n->a->v), "super") && c->s->kind == SC_FUNC && !c->s->comp &&
		(sym_get(c->s, (Val)lit("__class__")) & S_FREE)) { // super() 等于 super(所在的类, 第一个参数)
		Val first = c->fastname->n ? c->fastname->a[0] : 0;
		if (first) {
			name_op(c, (Val)lit("__class__"), LOAD);
			name_op(c, first, LOAD);
			emit(c, I_CALL, 2);
			return;
		}
	}
	for (int i = 0; i < l->n; i++)
		expr(c, l->p[i]);
	c->curline = n->line;
	emit(c, I_CALL, l->n);
}

static void fstr(C *c, Node *n)
{
	for (int i = 0; i < n->list.n; i++) {
		Node *e = n->list.p[i];
		if (e->kind == N_CONST) {
			load_const(c, e->v);
			continue;
		}
		expr(c, e->a);
		if (e->b)
			fstr(c, e->b);
		emit(c, I_FORMAT, e->op | (e->b ? 256 : 0));
	}
	if (n->list.n != 1)
		emit(c, I_JOIN, n->list.n);
}

static void expr(C *c, Node *n)
{
	Label end = LABEL;
	int line = c->curline;
	c->curline = n->line;
	switch (n->kind) {
	case N_CONST: load_const(c, n->v); break;
	case N_NAME: name_op(c, n->v, LOAD); break;
	case N_BIN:
		expr(c, n->a);
		expr(c, n->b);
		c->curline = n->line;
		emit(c, I_BINOP, n->op);
		break;
	case N_UN: expr(c, n->a); emit(c, I_UNARY, n->op); break;
	case N_AND: case N_OR:
		for (int i = 0; i < n->list.n; i++) {
			expr(c, n->list.p[i]);
			if (i + 1 < n->list.n)
				jump(c, n->kind == N_AND ? I_JMP_FALSE_KEEP : I_JMP_TRUE_KEEP, &end);
		}
		bind(c, &end);
		break;
	case N_CMP: {
		Label clean = LABEL;
		expr(c, n->a);
		for (int i = 0; i < n->list.n; i++) {
			Node *r = n->list.p[i];
			expr(c, r->a);
			c->curline = n->line;
			if (i + 1 < n->list.n) { // a < b < c: b只计算一次
				emit(c, I_DUP, 0);
				emit(c, I_ROT3, 0);
				emit(c, I_COMPARE, r->op);
				jump(c, I_JMP_FALSE_KEEP, &clean);
			} else {
				emit(c, I_COMPARE, r->op);
			}
		}
		if (n->list.n > 1) {
			jump(c, I_JMP, &end);
			bind(c, &clean);
			emit(c, I_ROT2, 0);
			emit(c, I_POP, 0);
			bind(c, &end);
		}
		break;
	}
	case N_COND: {
		Label other = LABEL;
		cond(c, n->a, false, &other);
		expr(c, n->b);
		jump(c, I_JMP, &end);
		bind(c, &other);
		expr(c, n->c);
		bind(c, &end);
		break;
	}
	case N_LAMBDA: function(c, n); break;
	case N_CALL: call_expr(c, n); break;
	case N_ATTR:
		expr(c, n->a);
		c->curline = n->line;
		emit(c, I_LOAD_ATTR, konst(c, mangle(c->s, n->v)));
		break;
	case N_INDEX:
		expr(c, n->a);
		expr(c, n->b);
		c->curline = n->line;
		emit(c, I_GETITEM, 0);
		break;
	case N_SLICE:
		n->a ? expr(c, n->a) : load_const(c, None);
		n->b ? expr(c, n->b) : load_const(c, None);
		n->c ? expr(c, n->c) : load_const(c, None);
		emit(c, I_SLICE, 0);
		break;
	case N_TUPLE: {
		bool all = n->list.n < 200;
		for (int i = 0; i < n->list.n; i++)
			all &= n->list.p[i]->kind == N_CONST;
		if (all) { // 常量元组只创建一次
			Val t = mk_tuple(n->list.n);
			for (int i = 0; i < n->list.n; i++)
				AS(Tuple, t)->a[i] = n->list.p[i]->v;
			load_const(c, t);
			break;
		}
		if (has_star(&n->list)) {
			star_list(c, &n->list, I_LIST, I_APPEND, I_EXTEND);
			emit(c, I_TOTUPLE, 0);
			break;
		}
	} // fallthrough
	case N_LIST: case N_SET:
		if (has_star(&n->list)) {
			if (n->kind == N_LIST)
				star_list(c, &n->list, I_LIST, I_APPEND, I_EXTEND);
			else
				star_list(c, &n->list, I_SET, I_SETADD, I_SETUPDATE);
			break;
		}
		for (int i = 0; i < n->list.n; i++)
			expr(c, n->list.p[i]);
		emit(c, n->kind == N_LIST ? I_LIST : n->kind == N_SET ? I_SET : I_TUPLE, n->list.n);
		break;
	case N_DICT: {
		bool star = n->list.n > 400;
		for (int i = 0; i < n->list.n; i += 2)
			star |= !n->list.p[i];
		if (star)
			emit(c, I_DICT, 0);
		for (int i = 0; i < n->list.n; i += 2) {
			if (n->list.p[i])
				expr(c, n->list.p[i]);
			expr(c, n->list.p[i + 1]);
			if (star)
				emit(c, n->list.p[i] ? I_MAPADD : I_DICTUPDATE, 0);
		}
		if (!star)
			emit(c, I_DICT, n->list.n / 2);
		break;
	}
	case N_LISTCOMP: case N_SETCOMP: case N_DICTCOMP: case N_GENEXP: comprehension(c, n); break;
	case N_YIELD:
		n->a ? expr(c, n->a) : load_const(c, None);
		emit(c, I_YIELD, 0);
		break;
	case N_YIELDFROM:
		expr(c, n->a);
		emit(c, I_GETITER, 0);
		load_const(c, None);
		emit(c, I_YIELD_FROM, 0);
		break;
	case N_FSTR: fstr(c, n); break;
	case N_WALRUS:
		expr(c, n->b);
		emit(c, I_DUP, 0);
		name_op(c, n->a->v, STORE);
		break;
	case N_STAR: syntax_error(cur_file, n->line, "can't use starred expression here");
	default: syntax_error(cur_file, n->line, "invalid syntax");
	}
	c->curline = line;
}

/* ---------------- 语句 ---------------- */

static Ctx *enter(C *c, int kind, int slot)
{
	if (c->nctx >= 40)
		syntax_error(cur_file, c->curline, "too many statically nested blocks");
	Ctx *x = &c->ctx[c->nctx++];
	*x = (Ctx){.kind = kind, .slot = slot};
	return x;
}

static void unbind_name(C *c, Val name) // except ... as name 结束时删除name
{
	load_const(c, None);
	name_op(c, name, STORE);
	name_op(c, name, DEL);
}

/* 离开第from层以及里面的各层语句 (return、break、continue) */
static void unwind(C *c, int from)
{
	int n = c->nctx;
	for (int i = n - 1; i >= from; i--) {
		Ctx *x = &c->ctx[i];
		c->nctx = i; // 善后的代码属于外面一层
		switch (x->kind) {
		case X_TRY: emit(c, I_ENDTRY, 0); break;
		case X_FINALLY: {
			emit(c, I_ENDTRY, 0);
			Ctx save = *x;
			body(c, save.final);
			*x = save;
			break;
		}
		case X_HANDLER:
			emit(c, I_ENDTRY, 0);
			emit(c, I_EXC_END, x->slot);
			if (x->name)
				unbind_name(c, x->name);
			break;
		case X_FINBODY: emit(c, I_EXC_END, x->slot); break;
		case X_WITH:
			emit(c, I_ENDTRY, 0);
			emit(c, I_WITH_EXIT, x->slot);
			break;
		}
	}
	c->nctx = n;
}

static void return_stmt(C *c, Node *n)
{
	bool plain = true;
	for (int i = 0; i < c->nctx; i++)
		plain &= c->ctx[i].kind == X_LOOP || c->ctx[i].kind == X_FOR;
	n->a ? expr(c, n->a) : load_const(c, None);
	if (!plain) {
		Ctx save[40];
		mcopy(save, c->ctx, sizeof(save)); // unwind里编译finally的语句会覆盖后面的项
		int t = temp(c, 1);
		emit(c, I_STORE_FAST, t);
		unwind(c, 0);
		mcopy(c->ctx, save, sizeof(save));
		emit(c, I_LOAD_FAST, t);
	}
	emit(c, I_RETURN, 0);
}

static void loop_jump(C *c, Node *n)
{
	int i = c->nctx - 1;
	while (i >= 0 && c->ctx[i].kind != X_LOOP && c->ctx[i].kind != X_FOR)
		i--;
	if (i < 0)
		syntax_error(cur_file, n->line, n->kind == N_BREAK ? "'break' outside loop" : "'continue' not properly in loop");
	Ctx save[40];
	mcopy(save, c->ctx, sizeof(save));
	unwind(c, i + 1);
	mcopy(c->ctx, save, sizeof(save));
	if (n->kind == N_BREAK) {
		if (c->ctx[i].kind == X_FOR)
			emit(c, I_POP, 0);
		jump(c, I_JMP, c->ctx[i].brk);
	} else {
		jump(c, I_JMP, c->ctx[i].cont);
	}
}

static void try_handlers(C *c, Node *n)
{
	Label handler = LABEL, end = LABEL;
	enter(c, X_TRY, 0);
	jump(c, I_TRY, &handler);
	body(c, &n->list);
	emit(c, I_ENDTRY, 0);
	c->nctx--;
	body(c, &n->orelse);
	jump(c, I_JMP, &end);
	bind(c, &handler);
	int slot = temp(c, 2);
	emit(c, I_EXC_BEGIN, slot);
	for (int i = 0; i < n->handlers.n; i++) {
		Node *h = n->handlers.p[i];
		Label next = LABEL, fail = LABEL;
		c->curline = h->line;
		if (h->a) {
			expr(c, h->a);
			emit(c, I_EXC_MATCH, slot + 1);
			jump(c, I_JMP_FALSE, &next);
		} else if (i + 1 < n->handlers.n) {
			syntax_error(cur_file, h->line, "default 'except:' must be last");
		}
		if (h->v) {
			emit(c, I_LOAD_FAST, slot + 1);
			name_op(c, h->v, STORE);
		}
		enter(c, X_HANDLER, slot)->name = h->v;
		jump(c, I_TRY, &fail);
		body(c, &h->list);
		emit(c, I_ENDTRY, 0);
		c->nctx--;
		emit(c, I_EXC_END, slot);
		if (h->v)
			unbind_name(c, h->v);
		jump(c, I_JMP, &end);
		bind(c, &fail); // except块里又有异常: 栈上是新的异常
		int t = temp(c, 2);
		emit(c, I_EXC_BEGIN, t);
		emit(c, I_EXC_END, slot);
		if (h->v)
			unbind_name(c, h->v);
		emit(c, I_LOAD_FAST, slot);
		emit(c, I_STORE_FAST, t);
		emit(c, I_RERAISE, t);
		bind(c, &next);
	}
	emit(c, I_RERAISE, slot);
	bind(c, &end);
}

static void try_stmt(C *c, Node *n)
{
	if (!n->final.n) {
		try_handlers(c, n);
		return;
	}
	Label fail = LABEL, end = LABEL;
	enter(c, X_FINALLY, 0)->final = &n->final;
	jump(c, I_TRY, &fail);
	if (n->handlers.n)
		try_handlers(c, n);
	else
		body(c, &n->list);
	emit(c, I_ENDTRY, 0);
	c->nctx--;
	body(c, &n->final);
	jump(c, I_JMP, &end);
	bind(c, &fail);
	int slot = temp(c, 2);
	emit(c, I_EXC_BEGIN, slot);
	enter(c, X_FINBODY, slot);
	body(c, &n->final);
	c->nctx--;
	emit(c, I_RERAISE, slot);
	bind(c, &end);
}

static void with_stmt(C *c, Node *n)
{
	Label fail = LABEL, end = LABEL, swallow = LABEL;
	int slot = temp(c, 4); // 原来正在处理的异常, 异常, __exit__, __enter__的结果
	expr(c, n->a);
	emit(c, I_WITH_ENTER, slot + 2);
	emit(c, I_STORE_FAST, slot + 3); // 赋值给目标也可能出错, 所以要放到TRY之后
	enter(c, X_WITH, slot + 2);
	jump(c, I_TRY, &fail);
	if (n->b) {
		emit(c, I_LOAD_FAST, slot + 3);
		target(c, n->b, STORE);
	}
	body(c, &n->list);
	emit(c, I_ENDTRY, 0);
	c->nctx--;
	c->curline = n->line;
	emit(c, I_WITH_EXIT, slot + 2);
	jump(c, I_JMP, &end);
	bind(c, &fail);
	emit(c, I_EXC_BEGIN, slot);
	emit(c, I_WITH_EXC, slot + 1);
	jump(c, I_JMP_TRUE, &swallow);
	emit(c, I_RERAISE, slot);
	bind(c, &swallow);
	emit(c, I_EXC_END, slot);
	bind(c, &end);
}

/* a, b = b, a 这样两边都是2项或3项的赋值: 直接在操作数栈上交换次序, 不建立元组 */
static bool swap_assign(C *c, Node *n)
{
	Node *t = n->list.p[0], *v = n->a;
	if (n->list.n != 1 || v->kind != N_TUPLE || (t->kind != N_TUPLE && t->kind != N_LIST))
		return false;
	if (v->list.n != t->list.n || (t->list.n != 2 && t->list.n != 3))
		return false;
	for (int i = 0; i < t->list.n; i++)
		if (t->list.p[i]->kind == N_STAR || v->list.p[i]->kind == N_STAR)
			return false;
	for (int i = 0; i < t->list.n; i++)
		expr(c, v->list.p[i]);
	if (t->list.n == 3)
		emit(c, I_ROT3, 0);
	emit(c, I_ROT2, 0);
	for (int i = 0; i < t->list.n; i++) // 仍然从左到右赋值
		target(c, t->list.p[i], STORE);
	return true;
}

static void stmt(C *c, Node *n)
{
	Label end = LABEL, other = LABEL;
	c->curline = n->line;
	switch (n->kind) {
	case N_EXPR:
		if (n->a->kind == N_CONST && !c->show)
			break;
		expr(c, n->a);
		emit(c, c->show ? I_PRINT_EXPR : I_POP, 0);
		break;
	case N_ASSIGN:
		if (swap_assign(c, n))
			break;
		expr(c, n->a);
		for (int i = 0; i < n->list.n; i++) {
			if (i + 1 < n->list.n)
				emit(c, I_DUP, 0);
			target(c, n->list.p[i], STORE);
		}
		break;
	case N_AUG: {
		Node *t = n->a;
		if (t->kind == N_NAME) {
			name_op(c, t->v, LOAD);
			expr(c, n->b);
			emit(c, I_INPLACE, n->op);
			name_op(c, t->v, STORE);
		} else if (t->kind == N_ATTR) {
			int name = konst(c, mangle(c->s, t->v));
			expr(c, t->a);
			emit(c, I_DUP, 0);
			emit(c, I_LOAD_ATTR, name);
			expr(c, n->b);
			emit(c, I_INPLACE, n->op);
			emit(c, I_ROT2, 0);
			emit(c, I_STORE_ATTR, name);
		} else {
			expr(c, t->a);
			expr(c, t->b);
			emit(c, I_DUP2, 0);
			emit(c, I_GETITEM, 0);
			expr(c, n->b);
			emit(c, I_INPLACE, n->op);
			emit(c, I_ROT3, 0);
			emit(c, I_SETITEM, 0);
		}
		break;
	}
	case N_ANN:
		if (n->b) {
			expr(c, n->b);
			target(c, n->a, STORE);
		}
		if (c->s->kind == SC_CLASS && n->a->kind == N_NAME) {
			load_const(c, None);
			emit(c, I_LOAD_NAME, konst(c, (Val)lit("__annotations__")));
			load_const(c, n->a->v);
			emit(c, I_SETITEM, 0);
		}
		break;
	case N_RETURN: return_stmt(c, n); break;
	case N_PASS: break;
	case N_BREAK: case N_CONTINUE: loop_jump(c, n); break;
	case N_DEL:
		for (int i = 0; i < n->list.n; i++)
			target(c, n->list.p[i], DEL);
		break;
	case N_IF:
		cond(c, n->a, false, &other);
		body(c, &n->list);
		if (n->orelse.n)
			jump(c, I_JMP, &end);
		bind(c, &other);
		body(c, &n->orelse);
		bind(c, &end);
		break;
	case N_WHILE: {
		Label top = LABEL;
		bind(c, &top);
		cond(c, n->a, false, &other);
		Ctx *x = enter(c, X_LOOP, 0);
		x->brk = &end, x->cont = &top;
		body(c, &n->list);
		c->nctx--;
		jump(c, I_JMP, &top);
		bind(c, &other);
		body(c, &n->orelse);
		bind(c, &end);
		break;
	}
	case N_FOR: {
		Label top = LABEL;
		expr(c, n->b);
		emit(c, I_GETITER, 0);
		bind(c, &top);
		c->curline = n->line;
		jump(c, I_FORITER, &other);
		target(c, n->a, STORE);
		Ctx *x = enter(c, X_FOR, 0);
		x->brk = &end, x->cont = &top;
		body(c, &n->list);
		c->nctx--;
		jump(c, I_JMP, &top);
		bind(c, &other);
		body(c, &n->orelse);
		bind(c, &end);
		break;
	}
	case N_DEF: case N_CLASS:
		for (int i = 0; i < n->deco.n; i++)
			expr(c, n->deco.p[i]);
		n->kind == N_DEF ? function(c, n) : class_def(c, n);
		for (int i = 0; i < n->deco.n; i++)
			emit(c, I_CALL, 1);
		name_op(c, n->v, STORE);
		break;
	case N_TRY: try_stmt(c, n); break;
	case N_WITH: with_stmt(c, n); break;
	case N_RAISE:
		if (n->a)
			expr(c, n->a);
		if (n->b)
			expr(c, n->b);
		emit(c, I_RAISE, (n->a != NULL) + (n->b != NULL));
		break;
	case N_ASSERT:
		cond(c, n->a, true, &end);
		if (n->b)
			expr(c, n->b);
		emit(c, I_ASSERT, n->b != NULL);
		bind(c, &end);
		break;
	case N_GLOBAL: case N_NONLOCAL: break;
	case N_IMPORT:
		for (int i = 0; i < n->list.n; i++) {
			Node *a = n->list.p[i];
			Str *full = AS(Str, a->v);
			uint32_t k = 0;
			while (k < full->len && full->s[k] != '.')
				k++;
			Val first = k == full->len ? a->v : (Val)intern_str(AS(Str, mk_strn(full->s, k)));
			emit(c, I_IMPORT, konst(c, a->v)); // 确认完整的名字存在
			if (a->v2) {
				name_op(c, a->v2, STORE);
				continue;
			}
			if (first != a->v) {
				emit(c, I_POP, 0);
				emit(c, I_IMPORT, konst(c, first));
			}
			name_op(c, first, STORE);
		}
		break;
	case N_FROM:
		emit(c, I_IMPORT, konst(c, n->v));
		if (!n->list.n) {
			emit(c, I_IMPORT_STAR, 0);
			break;
		}
		for (int i = 0; i < n->list.n; i++) {
			Node *a = n->list.p[i];
			emit(c, I_IMPORT_FROM, konst(c, a->v));
			name_op(c, a->v2 ? a->v2 : a->v, STORE);
		}
		emit(c, I_POP, 0);
		break;
	default: syntax_error(cur_file, n->line, "invalid syntax");
	}
}

static void body(C *c, Nodes *l)
{
	for (int i = 0; i < l->n; i++)
		stmt(c, l->p[i]);
}

Code *compile(Node *mod, Str *file, int mode)
{
	cur_file = file;
	static bool once;
	if (!once) {
		gc_root(&cur_file, sizeof(cur_file));
		gc_root(&scope_names, sizeof(scope_names));
		once = true;
	}
	scope_names = AS(Dict, mk_dict());
	Scope *s = scope_new(SC_MODULE, NULL);
	visit_all(&mod->list, s);
	analyze(s);
	number_cells(s);
	C c;
	sub_init(&c, NULL, s);
	c.show = mode == 's';
	if (mode == 'e') { // eval: 只能有一个表达式
		if (mod->list.n != 1 || mod->list.p[0]->kind != N_EXPR)
			syntax_error(file, 1, "invalid syntax");
		expr(&c, mod->list.p[0]->a);
	} else {
		if (is_doc(&mod->list) && mode == 'x') {
			load_const(&c, mod->list.p[0]->a->v);
			emit(&c, I_STORE_NAME, konst(&c, (Val)lit("__doc__")));
		}
		body(&c, &mod->list);
		load_const(&c, None);
	}
	emit(&c, I_RETURN, 0);
	Code *k = finish(&c, "<module>");
	scope_names = NULL;
	return k;
}
