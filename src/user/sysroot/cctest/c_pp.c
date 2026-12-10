/* 预处理器: 对象宏、函数宏、#与##、可变参数宏、条件编译、嵌套展开、预定义宏 */
#include "check.h"

#define N 10
#define SQUARE(x) ((x) * (x))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define STR(x) #x
#define XSTR(x) STR(x)
#define CAT(a, b) a##b
#define COUNT_ARGS(...) count_args(__VA_ARGS__, -1)
#define FIRST(x, ...) x
#define EMPTY
#define TWICE(x) x x
#define F(x) G(x)
#define G(x) (x + 1)

static int count_args(int a, ...)
{
	(void)a;
	return 0;
}

#if N > 5 && defined(N)
#define BIG 1
#elif N > 0
#define BIG 2
#else
#define BIG 3
#endif

#ifdef UNDEFINED_THING
#error "should not happen"
#endif

#ifndef N
#error "N must be defined"
#endif

#if 0
this is not C at all ' "
#endif

#define VERSION 3
#if VERSION == 1
int ver = 1;
#elif VERSION == 3
int ver = 3;
#else
int ver = 0;
#endif

#undef VERSION
#ifdef VERSION
#error "VERSION should be undefined"
#endif

#if (2 + 3) * 4 == 20 && !0 && (1 ? 5 : 6) == 5 && (-1 < 0) && (0x10 == 16)
int arith_ok = 1;
#else
int arith_ok = 0;
#endif

int main(void)
{
	int SELF = 5;
#define SELF SELF + 1   /* 宏展开时不会再展开自己 */
	CHECK(N, 10);
	CHECK(SQUARE(3 + 1), 16);
	CHECK(MAX(3, 7), 7);
	CHECK(MAX(SQUARE(2), 3), 4);
	CHECK(sizeof(STR(hello)), 6);
	CHECK(STR(a + b)[2], '+');
	CHECK(sizeof(XSTR(N)), 3);   /* "10" */
	int CAT(var, 1) = 42;
	CHECK(var1, 42);
	CHECK(CAT(1, 2), 12);
	CHECK(FIRST(7, 8, 9), 7);
	CHECK(TWICE(1 +) 1, 3);
	CHECK(F(F(1)), 3);
	CHECK(SELF, 6);
	CHECK(BIG, 1);
	CHECK(ver, 3);
	CHECK(arith_ok, 1);
	CHECK(__LINE__, 84);
	CHECK(__STDC__, 1);
#ifdef __riscv
	CHECK(__riscv_xlen, 64);
#endif
	CHECK(sizeof(__FILE__) > 1, 1);
	CHECK(COUNT_ARGS(1, 2, 3), 0);
	EMPTY CHECK(1, 1);
#ifdef __ASTRA_GCC__
	CHECK(__ASTRA_GCC__ >= 1, 1);
#endif
	CHECK(sizeof("ab" "cd"), 5);
	DONE();
}
