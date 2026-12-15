/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	Astra的Python解释器 /bin/python —— 各模块共用的声明

	源代码 --lex.c--> 记号 --parse.c--> 语法树 --compile.c--> 字节码 --vm.c--> 执行

	  sys.c       平台层: Astra的系统调用, 或者宿主机的标准C库 (PY_HOST, 用于开发和对比测试)
	  gc.c        内存: 保守式标记-清除垃圾回收
	  num.c       任意精度整数、浮点数与十进制的精确转换
	  fmath.c     数学函数 (sin、exp、log ...)
	  object.c    类型、属性、字典、比较、转换成字符串
	  builtin.c   内置类型的方法; func.c 内置函数与模块
*/
#ifndef PY_H
#define PY_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define raise py_raise     // 宿主机的<signal.h>里有同名函数

/* ---------------- sys.c: 平台层 ---------------- */

void *os_heap(size_t n);                              // 申请一大段连续内存 (只占地址, 用到时才分配物理页)
char *os_read_file(const char *path, size_t *len);    // 读入整个文件 (GC内存), 失败返回NULL
int os_open(const char *path, int mode);              // mode: 'r' 'w' 'a'; 失败返回-1
long os_read(int fd, void *buf, size_t n);
long os_write(int fd, const void *buf, size_t n);
void os_close(int fd);
bool os_remove(const char *path);
int os_listdir(const char *path, void (*each)(const char *name)); // 失败返回-1
bool os_isatty(int fd);
uint64_t os_time_us(void);                            // 单调时钟, 微秒
void os_sleep_us(uint64_t us);
void os_exit(int code) __attribute__((noreturn));
void os_catch_interrupt(volatile bool *flag);         // Ctrl-C时把*flag置为真
void os_abort(const char *msg) __attribute__((noreturn)); // 解释器内部错误

void mcopy(void *dst, const void *src, size_t n);     // 允许重叠
void mzero(void *dst, size_t n);
int mcmp(const void *a, const void *b, size_t n);
size_t slen(const char *s);
bool seq(const char *a, const char *b);

/* ---------------- gc.c ---------------- */

void gc_init(void *stack_base);
void *gc_alloc(size_t n);          // 内容会被扫描 (其中的指针使目标存活), 已清零
void *gc_atomic(size_t n);         // 内容不含指针 (字符串、数字), 不清零
void gc_root(void *p, size_t n);   // 登记一段静态内存作为根
void gc_collect(void);
size_t gc_live(void);              // 上一次回收后存活的字节数
extern unsigned gc_count;

/* ---------------- 值与对象 ---------------- */

/*
	值是一个64位字: 最低位为1表示小整数 (其余63位是数值), 否则是对象指针; 0表示"没有值"
	小整数的运算因此不需要申请内存
*/
typedef uintptr_t Val;

#define IS_SM(v) ((v) & 1)
#define SM(i) ((Val)((uint64_t)(int64_t)(i) << 1 | 1))
#define SMV(v) ((int64_t)(v) >> 1)
#define SM_MAX (((int64_t)1 << 62) - 1)
#define SM_MIN (-((int64_t)1 << 62))

/* 对象在内存中的布局; 用户定义的类继承父类的kind, 所以C代码按kind判断就能处理子类 */
typedef enum Kind {
	K_OBJECT, K_NONE, K_BOOL, K_INT, K_FLOAT, K_STR, K_LIST, K_TUPLE, K_DICT, K_SET, K_RANGE, K_SLICE,
	K_FUNC, K_BUILTIN, K_BOUND, K_TYPE, K_MODULE, K_ITER, K_GEN, K_EXC, K_PROPERTY, K_STATIC, K_CLASSM,
	K_SUPER, K_FILE, K_CELL, K_VIEW, K_NOTIMPL, K_ELLIPSIS,
} Kind;

typedef struct Type Type;
typedef struct Dict Dict;

typedef struct Obj {
	Type *type;
	Dict *dict;            // 实例属性 (没有则为NULL)
} Obj;

typedef struct Int { Obj o; bool neg; uint32_t n; uint32_t d[]; } Int; // 超出小整数范围的整数: 2^32进制, 低位在前
typedef struct Float { Obj o; double v; } Float;
typedef struct Str { Obj o; uint64_t hash; uint32_t len, nch; bool interned; char s[]; } Str; // UTF-8; nch是字符数
typedef struct List { Obj o; Val *a; size_t n, cap; } List;
typedef struct Tuple { Obj o; size_t n; Val a[]; } Tuple;
typedef struct DEnt { Val k, v; uint64_t h; } DEnt;    // k为0: 已删除
struct Dict { Obj o; DEnt *e; uint32_t *ix; uint32_t used, live, ecap, mask; }; // 字典与集合 (集合的v是None)
typedef struct Range { Obj o; Val start, stop, step, len; } Range;
typedef struct Slice { Obj o; Val start, stop, step; } Slice;
typedef struct Cell { Obj o; Val v; } Cell;            // 被内层函数引用的变量

typedef Val (*CFn)(int argc, Val *argv, Dict *kw);
/* 内置函数的描述: names是参数名(逗号分隔), 用来接收关键字参数; max为-1表示参数个数不限, 关键字参数原样传入 */
typedef struct BDef { const char *name; CFn fn; int min, max; const char *names; } BDef;
typedef struct Builtin { Obj o; const BDef *def; bool method; } Builtin; // method: 类型的方法, 取出时要绑定对象
typedef struct Bound { Obj o; Val fn, self; } Bound;   // 绑定了对象的方法

typedef struct Code {
	uint32_t *op;          // 指令: 低8位操作码, 高24位操作数
	uint32_t *line;        // 每条指令的行号
	uint32_t nop;
	Val *consts;
	uint32_t nconst;
	Str *name, *qual, *file;
	Str **fast;            // 局部变量名 (参数在最前面); 编译器的临时变量没有名字
	uint32_t nfast, nstack;
	uint32_t nparam, nposonly, nkwonly; // 普通参数个数 (含仅限位置的)、仅限关键字的参数个数
	bool varargs, varkw, generator;
	uint32_t ncell, nfree; // 单元变量: 先是自己的(被内层引用), 然后是外层的
	Str **cellname;
	int *cellparam;        // 单元变量同时是参数时, 参数的编号; 否则-1
	int *freemap;          // 外层变量在外层函数的单元数组中的编号
	Val doc;
} Code;

typedef struct Func { Obj o; Code *code; Str *name, *qual; Val defaults; Dict *kwdef; Val *closure; Dict *globals; Val doc; } Func;
typedef struct Module { Obj o; Str *name; } Module;    // 变量在o.dict里
typedef struct Property { Obj o; Val get, set, del; } Property;
typedef struct Wrap { Obj o; Val fn; } Wrap;           // staticmethod / classmethod
typedef struct Super { Obj o; Type *cls; Val self; } Super;
typedef struct Exc { Obj o; Val args, cause, context, tb; bool suppress; } Exc;
typedef struct File { Obj o; int fd; char mode; bool eof; Str *name; char *buf; size_t pos, len; } File;
typedef struct View { Obj o; Dict *d; int what; } View; // dict.keys()/values()/items()

/* 各种内置迭代器共用一个结构, next由种类决定 */
typedef struct Iter { Obj o; bool (*next)(struct Iter *, Val *); Val a, b, c; int64_t i, n; } Iter;

struct Type {
	Obj o;
	Str *name;
	Kind kind;
	bool user;             // 由class语句创建
	Val bases;             // tuple
	Val mro;               // tuple: 方法查找顺序, 第一个是自己
	Dict *d;               // 类的属性
};

#define NBLOCK 20
typedef struct Frame {
	struct Frame *back;
	Code *code;
	Dict *globals, *locals; // locals: 模块与类体的名字空间
	Val *cells;
	uint32_t *pc;          // 下一条指令
	uint32_t sp;           // 操作数栈的高度 (只在生成器暂停时有意义)
	int nblock;
	struct { uint32_t pc, sp; } block[NBLOCK];
	Val handled;           // 正在处理的异常 (except块内)
	bool entry;            // 从这一帧返回时离开run()
	struct Gen *gen;
	Val fast[];            // 局部变量, 之后是操作数栈
} Frame;

typedef struct Gen { Obj o; Frame *f; bool running, done, started; } Gen;

/* 异常从C代码中抛出: 跳回最近的恢复点 */
typedef struct Jump { void *buf[5]; struct Jump *prev; Frame *frame; char *ftop; int depth, nactive; } Jump;

/* 解释器的全局状态 (整个结构是GC的根) */
typedef struct Global {
	Frame *frame;
	Jump *jump;
	char *fbase, *ftop, *fend; // 栈帧放在单独的一段内存里, 先进后出
	Val exc;               // 正在传播的异常
	int depth;             // Python函数的嵌套深度
	int limit;             // 嵌套深度的上限
	bool yielded;          // 刚结束的run()是因为yield, 而不是返回
	bool reraise;          // 重新抛出: 不再记录当前位置
	char *stack_limit;     // C栈不能低于这里
	Dict *builtins, *modules, *interned;
	Module *main;
	Dict *files;           // 以写方式打开、还没有关闭的文件
	Val argv, path;
	Val active[200];       // repr正在转换的容器
	int nactive;
} Global;
extern Global G;
extern volatile bool interrupted;
extern Obj none_obj, true_obj, false_obj, notimpl_obj, ellipsis_obj;

#define None ((Val)&none_obj)
#define True ((Val)&true_obj)
#define False ((Val)&false_obj)
#define NotImpl ((Val)&notimpl_obj)
#define BOOL(c) ((c) ? True : False)

#define AS(T, v) ((T *)(v))
#define TYPE(v) (IS_SM(v) ? &t_int : AS(Obj, v)->type)
#define KIND(v) (IS_SM(v) ? K_INT : AS(Obj, v)->type->kind)
#define IS(v, k) (KIND(v) == (k))
#define STR(v) (AS(Str, v)->s)

extern Type t_object, t_type, t_none, t_bool, t_int, t_float, t_str, t_list, t_tuple, t_dict, t_set, t_frozenset,
	t_range, t_slice, t_func, t_builtin, t_bound, t_module, t_iter, t_gen, t_property, t_static, t_classm, t_super,
	t_file, t_cell, t_view, t_notimpl, t_ellipsis;

/* 异常类型 */
#define EXC_LIST(X) \
	X(BaseException, 0) X(SystemExit, BaseException) X(KeyboardInterrupt, BaseException) X(GeneratorExit, BaseException) \
	X(Exception, BaseException) X(StopIteration, Exception) X(ArithmeticError, Exception) \
	X(ZeroDivisionError, ArithmeticError) X(OverflowError, ArithmeticError) X(AssertionError, Exception) \
	X(AttributeError, Exception) X(EOFError, Exception) X(ImportError, Exception) X(ModuleNotFoundError, ImportError) \
	X(LookupError, Exception) X(IndexError, LookupError) X(KeyError, LookupError) X(MemoryError, Exception) \
	X(NameError, Exception) X(UnboundLocalError, NameError) X(OSError, Exception) X(FileNotFoundError, OSError) \
	X(RuntimeError, Exception) X(RecursionError, RuntimeError) X(NotImplementedError, RuntimeError) \
	X(SyntaxError, Exception) X(IndentationError, SyntaxError) X(TypeError, Exception) X(ValueError, Exception) \
	X(UnicodeError, ValueError)
#define X(n, b) extern Type e_##n;
EXC_LIST(X)
#undef X

/* ---------------- object.c ---------------- */

void object_init(void);
void *new_obj(Type *t, size_t size);
Val mk_str(const char *s);
Val mk_strn(const char *s, size_t n);
Str *str_alloc(size_t len);                    // 内容由调用者填写, 之后调用str_done
Val str_done(Str *s);
Str *intern(const char *s);
Str *lit(const char *s);                     // 同intern, 但只能用于字符串常量 (按地址缓存)
Str *intern_str(Str *s);
uint32_t str_off(Str *s, uint32_t ch);         // 第ch个字符的字节偏移
int utf8_len(const char *s, const char *end);  // 从s开始的一个字符占几个字节
uint32_t utf8_get(const char *s, int *n);
int utf8_put(char *s, uint32_t c);
Val mk_float(double d);
Val mk_int(int64_t v);
Val mk_list(size_t n);                         // 长度为n, 元素待填写
Val mk_tuple(size_t n);
Val mk_tuple2(Val a, Val b);
void list_push(List *l, Val v);
Val mk_dict(void);
Val mk_set(Type *t);
Val mk_cell(Val v);
Val mk_bound(Val fn, Val self);
Val mk_builtin(const BDef *def);
Iter *mk_iter(bool (*next)(Iter *, Val *), Val a);
Type *mk_type(Str *name, Val bases, Dict *d);
void type_init(Type *t, const char *name, Kind k, Type *base);
void type_add(Type *t, const BDef *defs);      // 把一组方法加进类型

Val dict_get(Dict *d, Val k);                  // 没有返回0
void dict_set(Dict *d, Val k, Val v);
bool dict_del(Dict *d, Val k);
void dict_clear(Dict *d);
Dict *dict_copy(Dict *d, Type *t);
bool dict_next(Dict *d, uint32_t *pos, DEnt **e);
void dict_update(Dict *d, Val src);
Val dget(Dict *d, const char *name);           // 键是字符串常量
void dset(Dict *d, const char *name, Val v);

uint64_t hash(Val v);
bool is_true(Val v);
bool equal(Val a, Val b);
int str_cmp(Str *a, Str *b);
bool less(Val a, Val b);
enum { C_LT, C_LE, C_EQ, C_NE, C_GT, C_GE, C_IN, C_NOTIN, C_IS, C_ISNOT };
Val compare(int op, Val a, Val b);
bool contains(Val container, Val x);

Val str_of(Val v);                             // str(v)
Val repr_of(Val v);
const char *type_name(Val v);
Val type_fullname(Type *t);

bool is_subtype(Type *a, Type *b);
bool is_instance(Val v, Val cls);              // cls可以是类型的元组
Val type_lookup(Type *t, Str *name);           // 沿MRO查找, 没有返回0
Val find_special(Val v, const char *name);     // 用户定义的类中的特殊方法, 已绑定; 没有返回0
Val get_attr(Val v, Str *name);
Val get_attr_opt(Val v, Str *name);            // 没有返回0
void set_attr(Val v, Str *name, Val x);        // x为0表示删除
bool get_method(Val v, Str *name, Val *fn, Val *self); // 取方法而不创建绑定对象

Val get_iter(Val v);
bool iter_next(Val it, Val *out);
Val to_list(Val v);                            // 新的列表
Val to_tuple(Val v);
size_t length(Val v);
Val get_item(Val v, Val i);
void set_item(Val v, Val i, Val x);            // x为0表示删除
Val mk_slice(Val a, Val b, Val c);
int64_t slice_bounds(Slice *s, int64_t n, int64_t *start, int64_t *step); // 返回元素个数
Val dir_of(Val v);

/* 不看用户定义的特殊方法的版本: 子类通过super()调用内置类型的方法时使用 */
bool equal_native(Val a, Val b);
uint64_t hash_native(Val v);
bool contains_native(Val c, Val x);
Val get_iter_native(Val v);
size_t length_native(Val v);
Val get_item_native(Val v, Val i);
void set_item_native(Val v, Val i, Val x);
Val default_repr(Val v);

/* 字符串拼接 */
typedef struct Buf { char *s; size_t n, cap; } Buf;
void buf_put(Buf *b, const void *s, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_putc(Buf *b, char c);
void buf_fill(Buf *b, char c, int64_t n);
void buf_str(Buf *b, Val s);
void buf_fmt(Buf *b, const char *fmt, ...);    // %s %d %c %S(Val字符串) %R(repr)
void buf_vfmt(Buf *b, const char *fmt, va_list ap);
Val buf_val(Buf *b);

/* ---------------- 异常 (vm.c) ---------------- */

void throw(Val exc) __attribute__((noreturn));
void raise(Type *t, const char *fmt, ...) __attribute__((noreturn));
void raise_val(Type *t, Val arg) __attribute__((noreturn));
Val mk_exc(Type *t, Val args);
bool protect(Val (*fn)(void *), void *arg, Val *out); // 调用fn; 有异常时返回false, *out是异常
void print_exception(Val exc);
bool exc_is(Val exc, Type *t);
void stack_check(void);                        // C函数递归太深时抛出RecursionError
Val call_kw(Val fn, int argc, Val *argv, Dict *kw, Val self); // self为0: 没有
bool take_interrupt(void);

/* ---------------- num.c ---------------- */

bool int_fits(Val v, int64_t *out);            // 能否放进int64
int64_t int_val(Val v, const char *what);      // 放不下抛出OverflowError
Val int_add(Val a, Val b);
Val int_sub(Val a, Val b);
Val int_mul(Val a, Val b);
void int_divmod(Val a, Val b, Val *q, Val *r); // 向下取整; 除数为0抛出异常
Val int_pow(Val a, Val b, Val mod);            // b >= 0; mod为0表示不取模
Val int_neg(Val a);
Val int_bits(char op, Val a, Val b);           // & | ^
Val int_shift(Val a, Val n, bool left);
int int_cmp(Val a, Val b);
int int_sign(Val a);
int64_t int_bitlen(Val a);
uint64_t int_hash(Val a);
Val int_str(Val v, int base);                  // 不带前缀
Val int_parse(const char *s, size_t n, int base, bool *ok); // 允许下划线、空白与前缀 (base为0时按前缀)
double int_double(Val v);                      // 正确舍入; 太大抛出OverflowError
Val int_from_double(double d);                 // 截断; nan、inf抛出异常
Val int_truediv(Val a, Val b);                 // a / b, 正确舍入

double float_parse(const char *s, size_t n, bool *ok);
Val float_repr(double d);                      // 最短的、能还原的十进制形式
void float_format(Buf *b, double d, char type, int prec, bool alt); // type: e f g r; 不含正号
int float_cmp_int(double d, Val i);            // -1 0 1; d是nan返回2

/* ---------------- fmath.c ---------------- */

double f_floor(double x), f_ceil(double x), f_trunc(double x), f_fmod(double x, double y), f_fabs(double x);
double f_sqrt(double x), f_exp(double x), f_log(double x), f_log2(double x), f_log10(double x), f_pow(double x, double y);
double f_sin(double x), f_cos(double x), f_tan(double x), f_atan(double x), f_atan2(double y, double x);
double f_asin(double x), f_acos(double x), f_sinh(double x), f_cosh(double x), f_tanh(double x);
double f_asinh(double x), f_acosh(double x), f_atanh(double x), f_expm1(double x), f_log1p(double x);
double f_ldexp(double m, int e), f_frexp(double x, int *e);
uint64_t dbits(double d);
double dfrom(uint64_t b);
bool is_nan(double d), is_inf(double d);

/* ---------------- 运算 (vm.c) ---------------- */

enum { B_ADD, B_SUB, B_MUL, B_DIV, B_FLOOR, B_MOD, B_POW, B_LSH, B_RSH, B_AND, B_OR, B_XOR, B_MATMUL };
Val binop(int op, Val a, Val b, bool inplace);
Val binop_native(int op, Val a, Val b, bool inplace);
Val neg(Val v);
Val call(Val fn, int argc, Val *argv, Dict *kw);
Val call1(Val fn, Val a);
Val call0(Val fn);
Val run_code(Code *c, Dict *globals, Dict *locals);
bool gen_resume(Gen *g, Val send, Val *out);   // 返回false表示结束, *out是返回值
bool gen_throw(Gen *g, Val exc, Val *out);     // 在暂停的位置抛出异常; 返回值同gen_resume
void gen_close(Gen *g);
Val import_module(Str *name);

/* ---------------- 编译 ---------------- */

typedef struct Node Node;
Node *parse(const char *src, size_t len, Str *file, bool interactive);
Code *compile(Node *mod, Str *file, int mode); // mode: 'x' 文件, 's' 交互 (表达式语句显示结果), 'e' 表达式
extern bool parse_incomplete;                  // 交互模式: 语法错误是因为输入还没有结束
void syntax_error(Str *file, int line, const char *fmt, ...) __attribute__((noreturn));

/* ---------------- builtin.c / func.c ---------------- */

void builtin_types_init(void);
void func_init(void);
Val format_value(Val v, Str *spec);            // format(v, spec)
Val str_percent(Str *fmt, Val args);
void out_write(const char *s, size_t n);       // 标准输出 (带缓冲)
void out_flush(void);
void err_flush(void);
void print_error_text(const char *s, size_t n);
Val builtin_module(Str *name);                 // math、time ...; 没有返回0
Val file_open(const char *path, char mode);
Val file_new(int fd, char mode, const char *name);
Val file_readline(File *f);
void files_flush(void);
void list_sort(List *l, Val key, bool reverse);
double float_of(Val v, const char *what);      // 转换成浮点数; 类型不对时的出错信息是what (含一个%s)
Val str_exc(Val exc);                          // 异常的默认文字
#define NARG(i) ((i) < argc && a[i])              // 内置函数的第i个参数给出了吗

#endif
