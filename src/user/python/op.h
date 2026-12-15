/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	虚拟机的指令: 一条指令32位, 低8位是操作码, 高24位是操作数
	注释写的是操作数栈的变化, 右边是栈顶; n: 操作数
	第二列是顺序执行时栈高度的变化 (n代表操作数), 编译器用它计算每个函数需要多大的栈
*/
#ifndef PY_OP_H
#define PY_OP_H

#define OP_LIST(X) \
	X(POP, -1)             /* a ->                                     */ \
	X(DUP, 1)              /* a -> a a                                 */ \
	X(DUP2, 2)             /* a b -> a b a b                           */ \
	X(ROT2, 0)             /* a b -> b a                               */ \
	X(ROT3, 0)             /* a b c -> c a b                           */ \
	X(CONST, 1)            /* -> 常量n                                 */ \
	X(LOAD_FAST, 1)        /* -> 局部变量n                             */ \
	X(STORE_FAST, -1)      /* a ->                                     */ \
	X(DEL_FAST, 0)         \
	X(LOAD_CELL, 1)        /* -> 单元变量n的值                         */ \
	X(STORE_CELL, -1)      \
	X(DEL_CELL, 0)         \
	X(LOAD_CLASSCELL, 1)   /* 类体中: 先找类的名字空间, 再找单元变量   */ \
	X(LOAD_GLOBAL, 1)      /* 名字是常量n                              */ \
	X(STORE_GLOBAL, -1)    \
	X(DEL_GLOBAL, 0)       \
	X(LOAD_NAME, 1)        /* 模块与类体: locals, globals, builtins    */ \
	X(STORE_NAME, -1)      \
	X(DEL_NAME, 0)         \
	X(LOAD_ATTR, 0)        /* o -> o.名字                              */ \
	X(STORE_ATTR, -2)      /* v o ->                                   */ \
	X(DEL_ATTR, -1)        \
	X(LOAD_METHOD, 1)      /* o -> 函数 self (self为0: 不是方法)       */ \
	X(GETITEM, -1)         /* o i -> o[i]                              */ \
	X(SETITEM, -3)         /* v o i ->                                 */ \
	X(DELITEM, -2)         \
	X(BINOP, -1)           /* a b -> a op b                            */ \
	X(INPLACE, -1)         \
	X(COMPARE, -1)         \
	X(UNARY, 0)            /* n: '-' '+' '~' '!'                       */ \
	X(JMP, 0)              \
	X(JMP_FALSE, -1)       /* a ->   a为假时跳转                       */ \
	X(JMP_TRUE, -1)        \
	X(JMP_FALSE_KEEP, -1)  /* 跳转时保留栈顶, 否则弹出 (and or)        */ \
	X(JMP_TRUE_KEEP, -1)   \
	X(GETITER, 0)          \
	X(FORITER, 1)          /* it -> it 下一项; 结束时弹出it并跳转      */ \
	X(LIST, 1 - n)         /* n个元素 -> 列表                          */ \
	X(TUPLE, 1 - n)        \
	X(SET, 1 - n)          \
	X(DICT, 1 - 2 * n)     \
	X(APPEND, -1)          /* 列表 (n个迭代器) v -> 列表 (...)         */ \
	X(SETADD, -1)          \
	X(MAPADD, -2)          /* 字典 (n个迭代器) k v -> 字典 (...)       */ \
	X(EXTEND, -1)          /* 列表 可迭代对象 -> 列表                  */ \
	X(SETUPDATE, -1)       \
	X(DICTUPDATE, -1)      /* n为1: 用于调用的**参数, 键不能重复       */ \
	X(TOTUPLE, 0)          \
	X(SLICE, -2)           /* a b c -> slice                           */ \
	X(CALL, -n)            /* f 参数*n -> 结果                         */ \
	X(CALL_METHOD, -n - 1) /* f self 参数*n -> 结果                    */ \
	X(CALL_KW, -n - 1)     /* f 参数*n 关键字名元组 -> 结果            */ \
	X(CALL_EX, -2)         /* f 列表 字典 -> 结果                      */ \
	X(FUNC, -2)            /* 默认值 仅关键字默认值 代码 -> 函数       */ \
	X(CLASS, -n - 1)       /* 函数 名字 父类*n -> 类                   */ \
	X(RETURN, -1)          \
	X(YIELD, 0)            /* v -> 送入的值                            */ \
	X(YIELD_FROM, -1)      /* it 送入的值 -> 结果; 未结束时停在本指令  */ \
	X(UNPACK, n - 1)       /* 序列 -> n项 (第一项在栈顶)               */ \
	X(UNPACK_EX, (n & 0xfff) + (n >> 12)) /* 带星号: 前面、后面的个数  */ \
	X(TRY, 0)              /* 登记异常处理入口n; 进入时栈上多一个异常  */ \
	X(ENDTRY, 0)           \
	X(EXC_BEGIN, -1)       /* 异常 -> ; 存入临时变量n+1, 原来正在处理的异常存入n */ \
	X(EXC_END, 0)          /* 恢复原来正在处理的异常                   */ \
	X(EXC_MATCH, 0)        /* 类型 -> 变量n中的异常是否属于它          */ \
	X(RERAISE, 0)          /* EXC_END, 再次抛出n+1                     */ \
	X(RAISE, -n)           \
	X(ASSERT, -n)          /* 抛出AssertionError                       */ \
	X(WITH_ENTER, 0)       /* 管理器 -> __enter__的结果; __exit__存入n */ \
	X(WITH_EXIT, 0)        \
	X(WITH_EXC, 1)         /* 用异常调用__exit__ -> 是否吞掉异常       */ \
	X(IMPORT, 1)           \
	X(IMPORT_FROM, 1)      /* 模块 -> 模块 值                          */ \
	X(IMPORT_STAR, -1)     \
	X(FORMAT, -(n >> 8))   /* n: 转换字符 + 是否有格式说明<<8          */ \
	X(JOIN, 1 - n)         /* n个字符串 -> 拼接                        */ \
	X(PRINT_EXPR, -1)      /* 交互模式: 显示表达式的值                 */

enum {
#define X(name, eff) I_##name,
	OP_LIST(X)
#undef X
};

#endif
