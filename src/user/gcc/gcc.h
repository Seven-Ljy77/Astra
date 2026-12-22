/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * Astra gcc: 运行在Astra里的简易C编译器 (Astra拓展, 本项目自行编写)
 *
 * 整体流程 (一次调用完成从源码到可执行ELF的全部工作, 没有单独的链接器):
 *
 *   hello.c ─ 预处理(cpp.c) ─ 词法(lex.c) ─ 语法与类型(parse.c type.c) ─ 代码生成(codegen.c) ─┐
 *   /usr/lib/libc.c ─ (同上) ──────────────────────────────────────────────────────────────────┤ 汇编文本
 *   /usr/lib/crt0.s ───────────────────────────────────────────────────────────────────────────┘
 *        ─→ 两遍汇编器(asm.c, 所有文件共用一张符号表) ─→ ELF写出(elf.c) ─→ 可执行文件
 *
 * 所有源文件(包括libc)放在一起汇编, 跨文件的函数调用和全局变量引用在汇编时直接解析,
 * 因此不需要目标文件格式、重定位和链接器
 *
 * 同一份源码可以编译成两个版本:
 *   - Astra版 (/usr/bin/gcc): 用户库提供系统调用, sys.c中的平台层用它们读写文件
 *   - 宿主机版 (make gcc-host, 定义GCC_HOST): 用标准C库, 方便开发时快速测试
 *
 * 设计参考: RISC-V指令集手册与psABI (指令编码、调用约定), ELF规范,
 *          chibicc (Rui Ueyama, MIT协议) 的"递归下降 + 栈式代码生成"思路; 代码为本项目自行编写
 */
#ifndef GCC_H
#define GCC_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GCC_VERSION "1.0"

/* ================= util.c: 内存、字符串与输出 ================= */

void *xalloc(size_t n);                 // 分配并清零, 失败直接退出 (编译器从不释放内存)
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *format(const char *fmt, ...);     // 格式化到新分配的字符串
size_t slen(const char *s);
bool seq(const char *a, const char *b);
bool sneq(const char *a, const char *b, size_t n);
bool starts_with(const char *s, const char *prefix);
bool ends_with(const char *s, const char *suffix);
char *schr(const char *s, int c);
char *srchr(const char *s, int c);
void mcopy(void *dst, const void *src, size_t n);
void mzero(void *dst, size_t n);
int  mcmp(const void *a, const void *b, size_t n);

/* 可增长的字节缓冲区 */
typedef struct Buf {
	char *data;
	size_t len, cap;
} Buf;
void buf_putc(Buf *b, char c);
void buf_write(Buf *b, const void *p, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);
void buf_vprintf(Buf *b, const char *fmt, va_list ap);
void buf_align(Buf *b, size_t align, char fill);

/* 指针数组 */
typedef struct Vec {
	void **data;
	int len, cap;
} Vec;
void vec_push(Vec *v, void *p);

/* 字符串到指针的哈希表 */
typedef struct HashEntry {
	char *key;
	int keylen;
	void *val;
} HashEntry;
typedef struct HashMap {
	HashEntry *buckets;
	int capacity, used;
} HashMap;
void *hashmap_get(HashMap *m, const char *key);
void *hashmap_get2(HashMap *m, const char *key, int keylen);
void hashmap_put(HashMap *m, const char *key, void *val);
void hashmap_put2(HashMap *m, const char *key, int keylen, void *val);
void hashmap_delete(HashMap *m, const char *key);
void hashmap_delete2(HashMap *m, const char *key, int keylen);

void eprintf(const char *fmt, ...);     // 输出到标准错误
void oprintf(const char *fmt, ...);     // 输出到标准输出
_Noreturn void fatal(const char *fmt, ...);  // "gcc: error: ..." 并退出

extern bool opt_verbose;

/* ================= sys.c: 平台层 (Astra或宿主机) ================= */

void *os_alloc(size_t n);
char *os_read_file(const char *path, size_t *len);   // 读入整个文件并在末尾补'\0', 失败返回NULL
bool  os_write_file(const char *path, const void *data, size_t len);
void  os_write(int fd, const void *data, size_t len);
_Noreturn void os_exit(int code);
uint64_t os_ticks(void);                             // 用于-v显示各阶段耗时 (单位: 毫秒)

/* ================= 源文件 ================= */

typedef struct File {
	char *name;
	int id;          // 编号, 用于给static符号生成唯一的标签
	char *contents;
} File;

/* ================= lex.c: 词法分析 ================= */

typedef struct Type Type;
typedef struct Node Node;
typedef struct Member Member;
typedef struct Obj Obj;
typedef struct Hideset Hideset;

typedef enum {
	TK_IDENT,    // 标识符
	TK_PUNCT,    // 运算符和标点
	TK_KEYWORD,  // 关键字 (预处理之后由标识符转换)
	TK_STR,      // 字符串字面量
	TK_NUM,      // 数字 (预处理之后由pp-number转换)
	TK_PP_NUM,   // 预处理阶段的数字
	TK_EOF,
} TokenKind;

typedef struct Token Token;
struct Token {
	TokenKind kind;
	Token *next;
	int64_t val;         // TK_NUM的值 (整数常量)
	double fval;         // TK_NUM的值 (浮点常量, ty为ty_float或ty_double)
	Type *ty;            // TK_NUM / TK_STR的类型
	char *loc;           // 在源码中的位置
	int len;
	char *str;           // TK_STR: 解码后的内容 (含结尾'\0')
	File *file;
	int line_no;
	bool at_bol;         // 位于行首
	bool has_space;      // 前面有空白
	Hideset *hideset;    // 宏展开时禁止再次展开的宏名
	Token *origin;       // 宏展开得到的token: 宏调用处的token (用于报错)
};

_Noreturn void error_at(File *f, char *loc, const char *fmt, ...);
_Noreturn void error_tok(Token *tok, const char *fmt, ...);
void warn_tok(Token *tok, const char *fmt, ...);
bool equal(Token *tok, const char *op);
Token *skip(Token *tok, const char *op);
bool consume(Token **rest, Token *tok, const char *str);
File *new_file(const char *name, char *contents);
Token *tokenize(File *file);
Token *tokenize_file(const char *path);
void convert_pp_tokens(Token *tok);
File **get_input_files(void);
int file_count(void);

/* ================= float.c: 浮点常量 ================= */

/* 解析p处的浮点常量, 正确舍入成float (single) 或double的二进制表示; *end指向数字之后、后缀之前 */
bool parse_float(char *p, char **end, bool single, uint64_t *bits);

/* ================= cpp.c: 预处理 ================= */

void cpp_init(void);
void cpp_add_include_path(const char *dir);
void cpp_define(const char *name, const char *value);   // 命令行的 -D
void cpp_undef(const char *name);
Token *preprocess(Token *tok);
char *search_include_paths(const char *filename);

/* ================= type.c / parse.c: 语法分析与类型 ================= */

/* 变量或函数 */
struct Obj {
	Obj *next;
	char *name;          // C中的名字
	char *label;         // 汇编中的标签 (全局对象; static对象会加上文件编号以免重名)
	Type *ty;
	Token *tok;
	bool is_local;
	int align;
	int offset;          // 局部变量: 相对帧指针s0的偏移
	bool is_function;
	bool is_definition;
	bool is_static;
	bool is_tentative;   // 没有初始值的全局变量定义 (放进.bss)
	bool is_rodata;      // 字符串字面量: 放进只读段
	char *init_data;     // 全局变量的初始值
	struct Relocation *rel;  // 初始值中的地址 (指向其他全局对象)
	/* 函数 */
	Obj *params;
	Node *body;
	Obj *locals;
	int stack_size;
	bool is_used;
	bool in_caller_frame;    // 形参: 由调用者放在栈上, 不另外分配位置
};

/* 全局变量初始值中的地址: 在offset处放 label + addend */
typedef struct Relocation {
	struct Relocation *next;
	int offset;
	char *label;
	long addend;
} Relocation;

typedef enum {
	ND_NULL_EXPR, // 什么也不做
	ND_ADD,       // +
	ND_SUB,       // -
	ND_MUL,       // *
	ND_DIV,       // /
	ND_NEG,       // 一元 -
	ND_MOD,       // %
	ND_BITAND,    // &
	ND_BITOR,     // |
	ND_BITXOR,    // ^
	ND_SHL,       // <<
	ND_SHR,       // >>
	ND_EQ,        // ==
	ND_NE,        // !=
	ND_LT,        // <
	ND_LE,        // <=
	ND_ASSIGN,    // =
	ND_COND,      // ?:
	ND_COMMA,     // ,
	ND_MEMBER,    // . (->会被转换成 (*p).m)
	ND_ADDR,      // 一元 &
	ND_DEREF,     // 一元 *
	ND_NOT,       // !
	ND_BITNOT,    // ~
	ND_LOGAND,    // &&
	ND_LOGOR,     // ||
	ND_RETURN,    // return
	ND_IF,        // if
	ND_FOR,       // for 和 while
	ND_DO,        // do-while
	ND_SWITCH,    // switch
	ND_CASE,      // case / default
	ND_BLOCK,     // { ... }
	ND_GOTO,      // goto
	ND_LABEL,     // 标号
	ND_FUNCALL,   // 函数调用
	ND_EXPR_STMT, // 表达式语句
	ND_VAR,       // 变量
	ND_NUM,       // 常量 (整数在val里, 浮点数在fval里)
	ND_CAST,      // 类型转换
	ND_MEMZERO,   // 把局部变量清零 (初始化用)
	ND_VA_START,  // __builtin_va_start: 可变参数区的地址
} NodeKind;

struct Node {
	NodeKind kind;
	Node *next;
	Type *ty;
	Token *tok;

	Node *lhs;
	Node *rhs;

	/* if / for / while / ?: */
	Node *cond;
	Node *then;
	Node *els;
	Node *init;
	Node *inc;

	/* break / continue 跳转的标签 */
	char *brk_label;
	char *cont_label;

	Node *body;           // 语句块
	Member *member;       // 结构体成员访问

	/* 函数调用 */
	Type *func_ty;
	Node *args;

	/* goto和标号 */
	char *label;
	char *unique_label;
	Node *goto_next;

	/* switch */
	Node *case_next;
	Node *default_case;
	long begin;           // case的值
	long end;             // case begin ... end (GNU扩展, 这里只用 begin == end)

	Obj *var;
	int64_t val;
	double fval;
};

typedef enum {
	TY_VOID,
	TY_BOOL,
	TY_CHAR,
	TY_SHORT,
	TY_INT,
	TY_LONG,
	TY_FLOAT,
	TY_DOUBLE,
	TY_ENUM,
	TY_PTR,
	TY_FUNC,
	TY_ARRAY,
	TY_STRUCT,
	TY_UNION,
} TypeKind;

struct Type {
	TypeKind kind;
	int size;            // sizeof
	int align;
	bool is_unsigned;
	Type *origin;        // typedef复制出来的类型指向原类型 (用于判断兼容)

	Type *base;          // 指针/数组的元素类型
	Token *name;         // 声明中的名字
	Token *name_pos;

	int array_len;       // 数组长度, -1表示未知 (例如 int a[] = {...} 解析初始值之前)

	/* 结构体/联合 */
	Member *members;
	bool is_flexible;

	/* 函数 */
	Type *return_ty;
	Type *params;
	bool is_variadic;
	bool has_params;     // 有原型 (区分 f() 和 f(void))
	Type *next;
};

struct Member {
	Member *next;
	Type *ty;
	Token *tok;
	Token *name;
	int idx;
	int align;
	int offset;
};

extern Type *ty_void;
extern Type *ty_bool;
extern Type *ty_char;
extern Type *ty_short;
extern Type *ty_int;
extern Type *ty_long;
extern Type *ty_schar;
extern Type *ty_uchar;
extern Type *ty_ushort;
extern Type *ty_uint;
extern Type *ty_ulong;
extern Type *ty_float;
extern Type *ty_double;

bool is_integer(Type *ty);
bool is_flonum(Type *ty);            // float或double
bool is_numeric(Type *ty);
bool is_struct(Type *ty);            // 结构体或联合
bool passed_by_ref(Type *ty);        // 大于16字节的结构体: 传参和返回都经过内存, 传递的是地址
bool is_compatible(Type *t1, Type *t2);
bool is_scalar(Type *ty);
Type *copy_type(Type *ty);
Type *pointer_to(Type *base);
Type *func_type(Type *return_ty);
Type *array_of(Type *base, int size);
Type *enum_type(void);
Type *struct_type(void);
void add_type(Node *node);
int align_to(int n, int align);
char *type_name(Type *ty);

Obj *parse(Token *tok, int tu_id);   // tu_id: 编译单元编号, 用于给static符号生成唯一标签
Node *new_cast(Node *expr, Type *ty);
int64_t const_expr(Token **rest, Token *tok);
bool is_const_expr(Node *node);
bool eval_truth(Node *node);         // 常量表达式作为条件时的真假

/* ================= codegen.c ================= */

/*
	每个函数、每个全局变量生成为一个独立的"块", 并记下它引用了哪些符号;
	驱动程序据此从main出发做可达性分析, 只把用到的块交给汇编器 (相当于链接器的 --gc-sections),
	否则每个程序都要带上整个libc
*/
typedef struct Chunk {
	char *label;          // 定义的符号; NULL表示文件头 (总是保留)
	Buf text;
	Vec refs;             // 引用的符号
	bool keep;
	struct Chunk *next;
} Chunk;

Chunk *codegen(Obj *prog, File *file);
/* 把块拼成汇编文本: all为真时输出全部块, 否则只输出keep的块 */
char *chunks_text(Chunk *c, bool all);

/* ================= asm.c / elf.c ================= */

typedef struct AsmInput {
	char *name;          // 文件名 (报错用)
	char *text;
} AsmInput;

/* 汇编的结果: 三个段的内容与装载地址, 入口地址 */
typedef struct AsmImage {
	uint64_t text_addr, data_addr, bss_addr;
	Buf text, data;
	uint64_t bss_size;
	uint64_t entry;
	int nsyms;
} AsmImage;

bool assemble(AsmInput *inputs, int n, AsmImage *img);
int asm_symbols(char ***names, uint64_t **addrs, int **secs);
Buf elf_write(AsmImage *img);

#endif
