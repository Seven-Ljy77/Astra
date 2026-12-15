/* 函数: 递归、多参数(超过8个经栈传递)、函数指针与回调、可变参数、static局部变量、返回各种宽度 */
#include "check.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static int fib(int n)
{
	return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

static int ack(int m, int n)
{
	if (m == 0)
		return n + 1;
	if (n == 0)
		return ack(m - 1, 1);
	return ack(m - 1, ack(m, n - 1));
}

static long many(int a, long b, char c, short d, int e, int f, int g, int h, int i, long j, char k, int l)
{
	return a + b * 10 + c * 100 + d * 1000 + e + f + g + h + i * 2 + j * 3 + k * 5 + l * 7;
}

/* 超过8个参数并且有局部变量: 第9个以后的参数在调用者的栈上 */
static long many_locals(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j)
{
	int local1 = a * 1000;
	long local2[3] = {i, j, h};
	char buf[40];
	buf[0] = (char)g;
	return local1 + local2[0] * 100 + local2[1] * 10 + local2[2] + b + c + d + e + f + buf[0];
}

static int add(int a, int b) { return a + b; }
static int mul(int a, int b) { return a * b; }

static int apply(int (*f)(int, int), int a, int b)
{
	return f(a, b);
}

static int counter(void)
{
	static int n = 100;
	return n++;
}

static int sum_ints(int n, ...)
{
	va_list ap;
	va_start(ap, n);
	int s = 0;
	for (int i = 0; i < n; i++)
		s += va_arg(ap, int);
	va_end(ap);
	return s;
}

/* 可变参数超过8个寄存器, 后面的参数在栈上 */
static long sum_longs(int n, ...)
{
	va_list ap;
	va_start(ap, n);
	long s = 0;
	for (int i = 0; i < n; i++)
		s += va_arg(ap, long);
	va_end(ap);
	return s;
}

static int fmt_len(const char *fmt, ...)
{
	char buf[100];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return n;
}

static char ret_char(int x) { return x; }
static short ret_short(int x) { return x; }
static unsigned ret_uint(long x) { return x; }
static _Bool ret_bool(int x) { return x; }

static int cmp_int(const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

static void (*handler)(int *);
static void double_it(int *p) { *p *= 2; }

typedef int (*binop)(int, int);
static binop table[] = {add, mul};

static int is_even(int n);
static int is_odd(int n) { return n == 0 ? 0 : is_even(n - 1); }
static int is_even(int n) { return n == 0 ? 1 : is_odd(n - 1); }

int main(void)
{
	CHECK(fib(20), 6765);
	CHECK(ack(2, 3), 9);
	CHECK(many(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12), 1 + 20 + 300 + 4000 + 5 + 6 + 7 + 8 + 18 + 30 + 55 + 84);
	CHECK(many_locals(1, 2, 3, 4, 5, 6, 7, 8, 9, 10), 1000 + 900 + 100 + 8 + 2 + 3 + 4 + 5 + 6 + 7);
	CHECK(apply(add, 3, 4), 7);
	CHECK(apply(mul, 3, 4), 12);
	CHECK(table[1](5, 6), 30);
	binop op = &add;
	CHECK((*op)(1, 1), 2);
	CHECK(counter(), 100);
	CHECK(counter(), 101);
	CHECK(sum_ints(4, 1, 2, 3, 4), 10);
	CHECK(sum_ints(0), 0);
	CHECK(sum_longs(10, 1L, 2L, 3L, 4L, 5L, 6L, 7L, 8L, 9L, 10000000000L), 10000000045L);
	CHECK(fmt_len("%d-%s", 1234, "ab"), 7);
	CHECK(ret_char(300), 44);
	CHECK(ret_short(-1), -1);
	CHECK(ret_uint(-1), 4294967295u);
	CHECK(ret_bool(7), 1);
	CHECK(is_even(10), 1);
	CHECK(is_odd(7), 1);

	int v[] = {5, 3, 9, 1, 7, 2, 8, 6, 4, 0, 11, 10};
	qsort(v, 12, sizeof(int), cmp_int);
	int sorted = 1;
	for (int i = 0; i < 12; i++)
		if (v[i] != i)
			sorted = 0;
	CHECK(sorted, 1);

	handler = double_it;
	int x = 21;
	handler(&x);
	CHECK(x, 42);

	/* 函数调用作为其他调用的参数 (嵌套调用时栈要对齐) */
	CHECK(add(add(1, 2), mul(add(1, 1), 3)), 9);
	CHECK(many(add(0, 1), 2, 3, 4, 5, 6, 7, 8, add(4, 5), 10, 11, mul(3, 4)), 1 + 20 + 300 + 4000 + 5 + 6 + 7 + 8 + 18 + 30 + 55 + 84);
	CHECK(strlen(__func__), 4);
	DONE();
}
