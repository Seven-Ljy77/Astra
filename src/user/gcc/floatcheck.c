/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）的测试。GPL v2。
 */
/*
	在宿主机上把 /usr/lib/libc.c 的浮点输入输出和 /usr/lib/libm.c 与glibc比较 (make libm-check)
	被测函数的名字都加了前缀 as_ (见floatcheck.sh), 所以能与glibc的同名函数链接在一起
	  - snprintf: 随机的格式和数值, 要求输出完全相同
	  - strtod、strtof、sscanf: 随机的字符串, 包括恰好在两个浮点数正中间的, 要求结果完全相同
	  - 数学函数: 以glibc的long double版本为准, 误差不超过1 ulp (ulp: 结果的最低一位代表的大小)
*/
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int as_snprintf(char *, size_t, const char *, ...);
double as_strtod(const char *, char **);
float as_strtof(const char *, char **);
int as_sscanf(const char *, const char *, ...);
/* libc.c引用的、这里用不到的符号 */
long as___syscall(void) { return -1; }
void as___sigreturn(void) {}
int as_main(void) { return 0; }
/* crt0.s里的开方指令 */
double as___fsqrt_d(double x) { return sqrt(x); }
float as___fsqrt_s(float x) { return sqrtf(x); }

static int fails;
static unsigned long seed = 88172645463325252ul;

static unsigned long rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 7;
	seed ^= seed << 17;
	return seed;
}

static double uniform(double a, double b) { return a + (b - a) * ((rnd() >> 11) * 0x1p-53); }

static double any_bits(void)
{
	union { unsigned long l; double d; } u = {rnd()};
	return u.d;
}

/* 各种类型的数: 任意二进制、短小数、整数、边界值、10的幂 */
static double any(void)
{
	static const double special[] = {0.0, -0.0, INFINITY, -INFINITY, NAN, 0.5, 1.5, 2.5, 9.5, 99.95, 250, 999999.5,
		1e5, 1e6, 1e-4, 1e-5, 9.9999e-5, 5e-324, 2.2250738585072014e-308, 1.7976931348623157e308};
	switch (rnd() % 6) {
	case 0: return (double)(long)(rnd() % 2000000 - 1000000) / 1000;
	case 1: return (double)(rnd() % 100000);
	case 2: return special[rnd() % (sizeof(special) / sizeof(*special))];
	case 3: return ldexp((double)(rnd() >> 44), (int)(rnd() % 80) - 60);
	case 4: return pow(10, (int)(rnd() % 40) - 20);
	default: return any_bits();
	}
}

static int same(double a, double b) { return memcmp(&a, &b, 8) == 0 || (a != a && b != b); }

static void check_printf(int n)
{
	static char a[4000], b[4000], f[64];
	int bad = 0;
	for (int i = 0; i < n; i++) {
		char *p = f;
		unsigned long r = rnd();
		*p++ = '%';
		for (int k = 0; k < 5; k++)
			if ((r >> 4 * k) % 4 == 0)
				*p++ = "-+ #0"[k];
		if (r >> 24 & 1)
			p += sprintf(p, "%d", (int)(r >> 28) % 30 & 31);
		if (r >> 25 & 1)
			p += sprintf(p, ".%d", (int)((r >> 34) % ((r >> 26 & 3) ? 22 : 400)));
		*p++ = "fegaFEGA"[r >> 50 & 7];
		*p = 0;
		double d = any();
		int x = snprintf(a, sizeof(a), f, d), y = as_snprintf(b, sizeof(b), f, d);
		/* glibc 2.35用 %#g 输出999999.5时少了末尾的0 ("1.e+06"), 不符合C标准, 不比较 */
		if (strchr(f, '#') && strcasestr(a, "1.e+"))
			continue;
		if ((x != y || strcmp(a, b)) && bad++ < 5)
			printf("snprintf %s of %a: glibc '%s', ours '%s'\n", f, d, a, b);
	}
	printf("snprintf: %d of %d differ\n", bad, n);
	fails += bad;
}

static void random_number_text(char *s)
{
	double d = any();
	float f = (float)d;
	switch (rnd() % 5) {
	case 0: {   /* 乱序的字符 */
		int len = (int)(rnd() % 12);
		for (int i = 0; i < len; i++)
			s[i] = "0123456789.eE+-pPinfatyINF "[rnd() % 27];
		s[len] = 0;
		return;
	}
	case 1: sprintf(s, "%.*g", (int)(rnd() % 20) + 1, d); return;
	case 2: sprintf(s, "%.60e", ((double)f + nextafterf(f, INFINITY)) / 2); return;             /* 两个float的中点 */
	case 3: sprintf(s, "%.780Le", ((long double)d + nextafter(d, INFINITY)) / 2); return;       /* 两个double的中点 */
	default: sprintf(s, "%s%lu.%lue%d", rnd() & 1 ? "-" : "", rnd() >> rnd() % 64, rnd() >> rnd() % 64, (int)(rnd() % 700) - 350);
	}
}

static void check_strtod(int n)
{
	static char s[4000];
	int bad = 0;
	for (int i = 0; i < n; i++) {
		char *e1, *e2;
		random_number_text(s);
		double x = strtod(s, &e1), y = as_strtod(s, &e2);
		int ok = same(x, y) && e1 == e2;
		float u = strtof(s, &e1), v = as_strtof(s, &e2);
		ok = ok && same(u, v) && e1 == e2;
		if (strlen(s) < 900) {
			double p1 = -7, p2 = -7;
			float q1 = -7, q2 = -7;
			int width = (int)(rnd() % 9) + 1;
			char fmt[20];
			sprintf(fmt, "%%%dlf%%f", width);
			int c1 = sscanf(s, fmt, &p1, &q1), c2 = as_sscanf(s, fmt, &p2, &q2);
			ok = ok && c1 == c2 && same(p1, p2) && same(q1, q2);
		}
		if (!ok && bad++ < 5)
			printf("strtod/strtof/sscanf differ on '%.80s'\n", s);
	}
	printf("strtod, strtof, sscanf: %d of %d differ\n", bad, n);
	fails += bad;
}

/* 以更精确的结果want为准, got差多少ulp */
static double ulps(double got, long double want)
{
	double w = (double)want;
	int e;
	if (same(got, w) || got == w)
		return isfinite(got) && got != 0 ? (double)(fabsl(got - want) / ldexpl(1, (frexp(w, &e), e - 53 < -1074 ? -1074 : e - 53))) : 0;
	if (!isfinite(w) || !isfinite(got))
		return 1e9;
	frexp(w, &e);
	return (double)(fabsl(got - want) / ldexpl(1, e - 53 < -1074 ? -1074 : e - 53));
}

typedef struct {
	const char *name;
	double (*f1)(double);
	long double (*g1)(long double);
	double (*f2)(double, double);
	long double (*g2)(long double, long double);
	double lo, hi;       // 第一个参数的范围
	double lo2, hi2;     // 第二个参数的范围
	int mode;            // 0 均匀; 'l' 取exp(均匀); 'b' 任意二进制表示
} Func;

#define F1(n, lo, hi, mode) extern double as_##n(double);
#define F2(n, lo, hi, lo2, hi2, mode) extern double as_##n(double, double);
#define FUNCS \
	F1(sin, -10, 10, 0) F1(sin, 0, 0, 'b') F1(cos, -10, 10, 0) F1(cos, 0, 0, 'b') F1(tan, -10, 10, 0) F1(tan, 0, 0, 'b') \
	F1(asin, -1, 1, 0) F1(acos, -1, 1, 0) F1(atan, -2, 2, 0) F1(atan, -20, 40, 'l') \
	F1(sinh, -20, 6.56, 'l') F1(cosh, -20, 6.56, 'l') F1(tanh, -20, 3, 'l') \
	F1(asinh, -20, 700, 'l') F1(acosh, 1, 2, 0) F1(acosh, 0, 700, 'l') F1(atanh, -1, 1, 0) \
	F1(exp, -745, 710, 0) F1(exp, -1, 1, 0) F1(exp2, -1080, 1025, 0) F1(expm1, -2, 2, 0) F1(expm1, -40, 6, 'l') \
	F1(log, -740, 709, 'l') F1(log, .5, 2, 0) F1(log2, -740, 709, 'l') F1(log2, .5, 2, 0) \
	F1(log10, -740, 709, 'l') F1(log10, .5, 2, 0) F1(log1p, -.9, 2, 0) F1(log1p, -40, 700, 'l') \
	F1(sqrt, 0, 0, 'b') F1(cbrt, 0, 0, 'b') F1(floor, -100, 100, 0) F1(ceil, 0, 0, 'b') F1(round, -100, 100, 0) \
	F1(rint, 0, 50, 'l') F1(trunc, 0, 0, 'b') \
	F2(pow, -3, 3, -200, 200, 'l') F2(pow, -50, 50, -15, 15, 'l') F2(pow, -.01, .01, -60000, 60000, 'l') F2(pow, 0, 0, 0, 0, 'b') \
	F2(atan2, -5, 5, -5, 5, 0) F2(atan2, 0, 0, 0, 0, 'b') F2(hypot, -5, 5, -5, 5, 0) F2(hypot, 0, 0, 0, 0, 'b') \
	F2(fmod, -100, 100, -5, 5, 0) F2(fmod, 0, 0, 0, 0, 'b') F2(remainder, -100, 100, -5, 5, 0) F2(remainder, 0, 0, 0, 0, 'b')
FUNCS
#undef F1
#undef F2
#define F1(n, lo, hi, mode) {#n, as_##n, n##l, NULL, NULL, lo, hi, 0, 0, mode},
#define F2(n, lo, hi, lo2, hi2, mode) {#n, NULL, NULL, as_##n, n##l, lo, hi, lo2, hi2, mode},
static const Func funcs[] = {FUNCS};

static void check_math(int n)
{
	for (int k = 0; k < (int)(sizeof(funcs) / sizeof(*funcs)); k++) {
		const Func *f = &funcs[k];
		double worst = 0, wx = 0, wy = 0;
		int inexact = 0;
		for (int i = 0; i < n; i++) {
			double x = f->mode == 'b' ? any_bits() : uniform(f->lo, f->hi);
			double y = f->mode == 'b' ? any_bits() : uniform(f->lo2, f->hi2);
			if (f->mode == 'l')
				x = exp(x);
			double got = f->f1 ? f->f1(x) : f->f2(x, y);
			long double want = f->f1 ? f->g1(x) : f->g2(x, y);
			double u = ulps(got, want);
			inexact += !same(got, (double)want) && got != (double)want;
			if (u > worst)
				worst = u, wx = x, wy = y;
		}
		printf("%-10s worst error %.3f ulp, %5.2f%% not correctly rounded\n", f->name, worst, 100.0 * inexact / n);
		if (worst > 1) {
			printf("    at %.17g %.17g\n", wx, wy);
			fails++;
		}
	}
}

int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 100000;
	check_printf(3 * n);
	check_strtod(3 * n);
	check_math(n);
	printf(fails ? "%d checks failed\n" : "libm-check: all checks passed\n", fails);
	return fails != 0;
}
