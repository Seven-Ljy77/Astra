/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/* 语法树: 所有节点用同一个结构, 各种节点用到的字段见注释 */
#ifndef PY_AST_H
#define PY_AST_H
#include "py.h"

typedef enum NodeKind {
	/* 表达式 */
	N_CONST,     // v
	N_NAME,      // v
	N_BIN,       // a op b (op是B_*)
	N_UN,        // op a ('-' '+' '~' '!')
	N_AND, N_OR, // list
	N_CMP,       // a, 然后 list是右侧的各项, 每项的op是C_*
	N_COND,      // a ? b : c
	N_LAMBDA,    // params, a
	N_CALL,      // a(list)  参数可以是 N_STAR N_DSTAR N_KW
	N_KW,        // v = a
	N_STAR, N_DSTAR, // a
	N_ATTR,      // a.v
	N_INDEX,     // a[b]
	N_SLICE,     // a:b:c
	N_LIST, N_TUPLE, N_SET, // list
	N_DICT,      // list: 键、值交替; **x 的键是NULL
	N_LISTCOMP, N_SETCOMP, N_DICTCOMP, N_GENEXP, // a (b是字典的值), list是N_COMPFOR
	N_COMPFOR,   // for a in b, list是各个if条件
	N_YIELD, N_YIELDFROM, // a
	N_FSTR,      // list: N_CONST或N_FMT
	N_FMT,       // a, op是转换('r' 's' 'a' 或0), b是格式说明(N_FSTR)或NULL
	N_WALRUS,    // a := b
	/* 语句 */
	N_EXPR,      // a
	N_ASSIGN,    // list(各个目标) = a
	N_AUG,       // a op= b
	N_ANN,       // a: ... = b (b可以是NULL)
	N_RETURN, N_PASS, N_BREAK, N_CONTINUE, // a
	N_DEL,       // list
	N_IF, N_WHILE, // a, list, orelse
	N_FOR,       // for a in b: list, orelse
	N_DEF,       // v, params, list, deco
	N_CLASS,     // v, args在params里, list, deco
	N_TRY,       // list, handlers, orelse, final
	N_HANDLER,   // except a as v: list
	N_RAISE,     // a from b
	N_WITH,      // with a as b: list
	N_ASSERT,    // a, b
	N_GLOBAL, N_NONLOCAL, // list: N_NAME
	N_IMPORT,    // list: N_ALIAS
	N_FROM,      // from v import list
	N_ALIAS,     // v as v2
	N_PARAM,     // v = a, op是P_*
	N_MODULE,    // list
} NodeKind;

enum { P_POSONLY, P_NORMAL, P_VARARGS, P_KWONLY, P_VARKW };

typedef struct Nodes { Node **p; int n, cap; } Nodes;

struct Node {
	NodeKind kind;
	int line, op;
	Node *a, *b, *c;
	Nodes list, orelse, handlers, final, params, deco;
	Val v, v2;
	struct Scope *scope;  // 编译器: 这个节点引入的作用域
};

void nodes_push(Nodes *l, Node *n);

#endif
