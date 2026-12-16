/* float与double: 常量、类型转换、运算、比较、条件、自增、初始化、传参与返回、可变参数 */
#include "check.h"
#include <float.h>
#include <stdarg.h>

/* 按二进制表示比较, 能区分 0.0 与 -0.0, 差一个最低位也算错 */
static long bits(double d) { union { double d; long l; } u; u.d = d; return u.l; }
static long fbits(float f) { union { float f; int i; } u; u.f = f; return u.i; }
#define SAME(x, want) check_(bits(x), want, #x, __FILE__, __LINE__)
#define FSAME(x, want) check_(fbits(x), want, #x, __FILE__, __LINE__)

static double gd = 0.1, gexpr = 1.0 / 3 + 2, gint = 7, garr[4] = {1.5, [2] = -2.5};
static float gf = 0.1, gff = 16777217.0f;
static int gi = 2.9, gcmp = 1.5 < 2 && !0.0;
static struct { char c; double d; float f[2]; } gs = {1, 2.5, {3.5f, 4.5}};
static double nan_, inf_, zero;

static double avg(double a, double b) { return (a + b) / 2; }
static float scale(float x, int k) { return x * k; }
static double many(double a, double b, double c, double d, double e, double f, double g, double h, double i, float j)
{
	return a + 10 * b + 100 * c + 1000 * d + 1e4 * e + 1e5 * f + 1e6 * g + 1e7 * h + 1e8 * i + 1e9 * j;
}
static double mixed(int a, double b, long c, float d, char e, double f) { return a + b * c - d * e + f; }
static double sum(int n, ...)
{
	va_list ap;
	va_start(ap, n);
	double s = 0;
	for (int i = 0; i < n; i++)
		s += va_arg(ap, double);
	s += va_arg(ap, int);
	va_end(ap);
	return s;
}

typedef struct { double x, y; } Point;
typedef struct { float r; int n; } Mixed;
typedef struct { double a, b, c; } Big;
typedef struct { char s[3]; } Small;
static Point turn(Point p) { return (Point){-p.y, p.x}; }
static Mixed next(Mixed m) { m.r *= 2; m.n++; return m; }
static Big grow(Big b, double k) { b.a *= k; b.b *= k; b.c *= k; return b; }
static Small swap(Small s) { char t = s.s[0]; s.s[0] = s.s[2]; s.s[2] = t; return s; }
static double sum_points(int n, ...)
{
	va_list ap;
	va_start(ap, n);
	double s = 0;
	for (int i = 0; i < n; i++) {
		Point p = va_arg(ap, Point);
		Big b = va_arg(ap, Big);
		s = s * 10 + p.x + p.y + b.c;
	}
	return s;
}

int main(void)
{
	/* 常量: 十进制转换成最近的二进制数 */
	SAME(0.1, 0x3fb999999999999a);
	SAME(1e23, 0x44b52d02c7e14af6);
	SAME(.5e1, 0x4014000000000000);
	SAME(0x1.8p1, 0x4008000000000000);
	SAME(1.7976931348623157e308, 0x7fefffffffffffff);
	SAME(4.9e-324, 1);
	SAME(9007199254740993.0, 0x4340000000000000);
	SAME(2.2250738585072011e-308, 0xfffffffffffff);
	FSAME(0.1f, 0x3dcccccd);
	FSAME(16777217.0f, 0x4b800000);
	FSAME(1e-45f, 1);
	SAME(DBL_EPSILON, 0x3cb0000000000000);
	FSAME(FLT_MAX, 0x7f7fffff);

	/* 大小与类型 */
	CHECK(sizeof(float), 4);
	CHECK(sizeof(double), 8);
	CHECK(sizeof(1.0f), 4);
	CHECK(sizeof(1.0f + 1), 4);
	CHECK(sizeof(1.0f + 1.0), 8);
	CHECK(sizeof(1 ? 1 : 2.0), 8);
	CHECK(sizeof(gs), 24);
	CHECK(_Alignof(double), 8);

	/* 全局变量的初始值 */
	SAME(gd, 0x3fb999999999999a);
	SAME(gexpr, 0x4002aaaaaaaaaaab);
	SAME(gint, 0x401c000000000000);
	SAME(garr[0] + garr[1] + garr[2], bits(-1.0));
	FSAME(gf, 0x3dcccccd);
	FSAME(gff, 0x4b800000);
	CHECK(gi, 2);
	CHECK(gcmp, 1);
	CHECK(gs.d == 2.5 && gs.f[0] == 3.5 && gs.f[1] == 4.5f, 1);

	/* 运算: 每一步都按IEEE 754舍入 */
	double a = 0.1, b = 0.2, c = 3;
	float f = 0.1f, g = 3;
	SAME(a + b, 0x3fd3333333333334);
	SAME(a - b, 0xbfb999999999999a);
	SAME(a * b, 0x3f947ae147ae147c);
	SAME(a / c, 0x3fa1111111111111);
	SAME(-a, 0xbfb999999999999a);
	FSAME(f * g, 0x3e99999a);
	FSAME(f / g, 0x3d088889);
	SAME(f * c, 0x3fd3333338000000);
	SAME(1 / c + 2 * a, 0x3fe1111111111111);
	SAME((a + b) * (c - a) / (c + b), 0x3fd1666666666667);
	CHECK(5 / 2 * 2.0 == 4, 1);
	CHECK(5 / 2.0 * 2 == 5, 1);

	/* 转换 */
	double big = 3e9, neg = -2.9;
	CHECK((int)neg, -2);
	CHECK((long)big, 3000000000);
	CHECK((unsigned)big, 3000000000u);
	CHECK((unsigned long)(big * big), 9000000000000000000ul);
	CHECK((char)65.9, 65);
	CHECK((short)(neg * 1000), -2900);
	CHECK((_Bool)0.1f, 1);
	CHECK((_Bool)zero, 0);
	long l = 9007199254740993;
	unsigned long ul = 18446744073709551615ul;
	unsigned u = 4000000000u;
	SAME(l, 0x4340000000000000);
	SAME(ul, 0x43f0000000000000);
	SAME(u, 0x41edcd6500000000);
	SAME(-5, 0xc014000000000000);
	FSAME(l, 0x5a000000);
	FSAME(0.3, 0x3e99999a);
	FSAME(9007199791611905L, 0x5a000001);
	int i = 7;
	i *= 1.5;
	CHECK(i, 10);
	i += 0.9;
	CHECK(i, 10);
	f = 1;
	f += 0.1;
	FSAME(f, 0x3f8ccccd);

	/* 比较; NaN与任何数都不相等 */
	inf_ = 1 / zero;
	nan_ = zero / zero;
	CHECK(a < b, 1);
	CHECK(a > b, 0);
	CHECK(a <= a, 1);
	CHECK(a >= b, 0);
	CHECK(a == 0.1, 1);
	CHECK(gf == 0.1, 0);
	CHECK(zero == -zero, 1);
	CHECK(inf_ > DBL_MAX, 1);
	CHECK(nan_ == nan_, 0);
	CHECK(nan_ != nan_, 1);
	CHECK(nan_ < 1 || nan_ >= 1, 0);
	CHECK(!(nan_ < 1), 1);

	/* 作为条件 */
	CHECK(a ? 1 : 2, 1);
	CHECK(zero ? 1 : 2, 2);
	CHECK(-zero ? 1 : 2, 2);
	CHECK(nan_ ? 1 : 2, 1);
	CHECK(!a, 0);
	CHECK(!0.0f, 1);
	CHECK(a && b, 1);
	CHECK(zero || f, 1);
	int n = 0;
	for (double x = 1; x > 0.01; x /= 2)
		n++;
	CHECK(n, 7);
	double w = 3;
	while (w)
		w--;
	CHECK(w == 0, 1);

	/* 自增自减: 后缀形式的值必须正好是原来的值 */
	double d = 0.1, e = 1e16, *p = &d;
	SAME(d++, 0x3fb999999999999a);
	SAME(d, 0x3ff199999999999a);
	SAME(e++, bits(1e16));
	SAME(++*p, 0x4000cccccccccccd);
	SAME((*p)--, 0x4000cccccccccccd);
	SAME(--d, bits(0.10000000000000009));
	double arr[3] = {1.5, 2.5};
	p = arr;
	CHECK(*p++ == 1.5 && *p == 2.5 && p[1] == 0 && p - arr == 1, 1);

	/* 传参与返回 */
	SAME(avg(1, 2), bits(1.5));
	FSAME(scale(1.5, 3), fbits(4.5f));
	SAME(many(1, 2, 3, 4, 5, 6, 7, 8, 9, 1), bits(1987654321.0));
	SAME(mixed(1, 2.5, 3, 0.5f, 4, 100), bits(106.5));
	SAME(sum(3, 1.5, 2.5f, -1.0, 4), bits(7.0));
	SAME(sum(10, .5, .5, .5, .5, .5, .5, .5, .5, .5, .5, 1), bits(6.0));
	double (*fp)(double, double) = avg;
	SAME(fp(avg(1, 3), avg(5, 7)), bits(4.0));
	Point pt = turn(turn((Point){1.5, 2.5}));
	CHECK(pt.x == -1.5 && pt.y == -2.5 && turn(pt).x == 2.5, 1);
	Mixed m = next(next((Mixed){1.25f, 5}));
	CHECK(m.r == 5 && m.n == 7, 1);
	Big bg = grow((Big){1, 2, 3}, 0.5);
	CHECK(bg.a == 0.5 && bg.b == 1 && bg.c == 1.5, 1);
	Small sm = swap((Small){"abc"});
	CHECK(sm.s[0] == 'c' && sm.s[1] == 'b' && sm.s[2] == 'a', 1);
	SAME(sum_points(2, pt, bg, (Point){1, 2}, (Big){0, 0, 4}), bits(-18.0));
	DONE();
}
