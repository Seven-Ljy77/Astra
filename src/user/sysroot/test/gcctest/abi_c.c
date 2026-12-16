/* 调用约定 (RISC-V psABI, LP64D): 与abi_s.s里的汇编函数互相调用, 汇编一侧直接按规定使用寄存器 */
#include "check.h"

typedef struct { double x, y; } Point;      /* fa0, fa1 */
typedef struct { float f; int n; } Mixed;   /* fa0, a0 */
typedef struct { long a; char b; } Pair;    /* a0, a1 */
typedef struct { double v[3]; } Big;        /* 传地址 */

double abi_mix(int a, double b, long c, float d);
Point abi_swap(Point p);
Mixed abi_next(Mixed m);
Pair abi_pair(Pair p);
double abi_ninth(double, double, double, double, double, double, double, double, double);
long abi_stack(long, long, long, long, long, long, long, double, Pair);
double abi_second(int n, ...);
double abi_big(Big b);
Big abi_make_big(double x);
unsigned abi_uint(unsigned x);
long abi_call(double (*fn)(Point p, unsigned u, float f, Mixed m));

static int called;

static double callback(Point p, unsigned u, float f, Mixed m)
{
	called = p.x == 1.5 && p.y == 2.5 && u == 4294967295u && f == 0.5f && m.f == 3 && m.n == -7;
	return 42;
}

int main(void)
{
	CHECK(abi_mix(1, 2.5, 3, 0.5f) == 1 * 1000 + 2.5 * 100 + 3 * 10 + 0.5, 1);
	Point p = abi_swap((Point){1.5, -2.5});
	CHECK(p.x == -2.5 && p.y == 1.5, 1);
	Mixed m = abi_next((Mixed){1.25f, -5});
	CHECK(m.f == 2.5f && m.n == -4, 1);
	Pair q = abi_pair((Pair){100, 'x'});
	CHECK(q.a == 'x' && q.b == 100, 1);
	CHECK(abi_ninth(1, 2, 3, 4, 5, 6, 7, 8, 9.5) == 9.5, 1);
	CHECK(abi_stack(1, 2, 3, 4, 5, 6, 7, 0.5, (Pair){1000, 23}), 1023);   /* 前一半在a7, 后一半在栈上 */
	CHECK(abi_second(1, 2.5, 3.5) == 3.5, 1);
	CHECK(abi_second(1, 2.5f, 3.5f) == 3.5, 1);
	CHECK(abi_big((Big){{1, 2, 4.5}}) == 4.5, 1);
	CHECK(abi_make_big(2.5).v[2] == 2.5, 1);
	CHECK(abi_uint(4000000000u) == 4000000000u, 1);
	CHECK(abi_call(callback), 42);
	CHECK(called, 1);
	DONE();
}
