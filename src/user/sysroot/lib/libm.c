/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）的数学库。GPL v2。
 * 参考: "把参数缩小到很小的范围, 再用级数, 用两个double之和保存中间结果" 是公开的数值方法
 *       (Dekker 1971 的双倍精度运算, Payne-Hanek 1983 的大参数缩减, 1 - x^2/2 与 log(1+f) 的
 *       误差补偿写法见于 fdlibm 的说明); 没有使用这些库的代码, 级数系数就是泰勒级数的系数。
 */
/*
 * libm.c: 数学函数 (gcc 的 -lm 会把这个文件一起编译)
 *
 * 大多数函数的步骤:
 *   1. 用恒等式缩小参数: sin按pi/2, exp按ln2, log按2的幂, atan按1/8
 *   2. 缩小后的参数用"头 + 尾"两个double表示 (类型DD), 头是结果的前53位, 尾是剩下的误差
 *   3. 级数只用来求比头小得多的修正量, 所以用普通double计算也不影响最后一位
 * pow的结果对误差最敏感 (误差会乘以指数), 全程用双倍精度计算
 *
 * 与glibc比较的误差见 docs/extensions/08-gcc.md
 */
#include <math.h>

/* crt0.s里的硬件开方指令 */
double __fsqrt_d(double x);
float __fsqrt_s(float x);

typedef unsigned long u64;

static u64 bits(double d)
{
	union { double d; u64 b; } u;
	u.d = d;
	return u.b;
}

static double from_bits(u64 b)
{
	union { u64 b; double d; } u;
	u.b = b;
	return u.d;
}

static int is_neg(double x) { return (int)(bits(x) >> 63); }
static int is_inf(double x) { return bits(x) << 1 == 0xffe0000000000000; }
static double pow2(int e) { return from_bits((u64)(e + 1023) << 52); }   /* -1022 <= e <= 1023 */

/* ================= 取整与拆分 ================= */

double fabs(double x) { return from_bits(bits(x) << 1 >> 1); }
double copysign(double x, double y) { return from_bits(bits(x) << 1 >> 1 | bits(y) >> 63 << 63); }

double trunc(double x)
{
	if (!(fabs(x) < 4503599627370496.0))   /* 2^52以上没有小数部分; NaN也从这里返回 */
		return x;
	return copysign((double)(long)x, x);
}

double floor(double x)
{
	double t = trunc(x);
	return t > x ? t - 1 : t;
}

double ceil(double x)
{
	double t = trunc(x);
	return t < x ? copysign(t + 1, x) : t;
}

double round(double x)   /* 一半时远离0 */
{
	double t = trunc(x);
	return fabs(x - t) >= 0.5 ? t + copysign(1, x) : t;
}

double rint(double x)    /* 一半时取偶数: 加上2^52后, 硬件的舍入正好发生在个位 */
{
	double a = fabs(x), big = 4503599627370496.0;
	if (!(a < big))
		return x;
	a = a + big;
	return copysign(a - big, x);
}

double nearbyint(double x) { return rint(x); }
long lround(double x) { return (long)round(x); }
long lrint(double x) { return (long)rint(x); }

double modf(double x, double *ip)
{
	*ip = trunc(x);
	return copysign(is_inf(x) ? 0 : x - *ip, x);
}

/* x = m * 2^e, 0.5 <= |m| < 1 */
double frexp(double x, int *e)
{
	*e = 0;
	if (x == 0 || x != x || is_inf(x))
		return x;
	int k = (int)(bits(x) >> 52 & 0x7ff);
	if (k == 0) {
		x *= 18014398509481984.0;   /* 非规格化数: 先乘2^54 */
		k = (int)(bits(x) >> 52 & 0x7ff) - 54;
	}
	*e = k - 1022;
	return from_bits((bits(x) & ~(0x7fful << 52)) | 1022ul << 52);
}

double ldexp(double x, int e)
{
	int k;
	double m = frexp(x, &k);
	if (m == 0 || m != m || is_inf(m))
		return x;
	if (e > 5000)
		e = 5000;
	if (e < -5000)
		e = -5000;
	e += k;
	/* 现在结果 = m * 2^e, 分两步乘; 只有最后一步可能舍入 */
	if (e > 1024)
		return m * pow2(1023) * 4;
	if (e > -1000)
		return m * 2 * pow2(e - 1);
	if (e < -1080)
		return m * pow2(-1000) * pow2(-1000);
	return m * pow2(e + 1000) * pow2(-1000);
}

double scalbn(double x, int e) { return ldexp(x, e); }

int ilogb(double x)
{
	int e;
	if (x == 0 || x != x)
		return -2147483647 - 1;
	if (is_inf(x))
		return 2147483647;
	frexp(x, &e);
	return e - 1;
}

double logb(double x)
{
	return x == 0 ? -HUGE_VAL : x != x || is_inf(x) ? x * x : ilogb(x);
}

double fmin(double x, double y)
{
	if (x != x)
		return y;
	if (y != y)
		return x;
	return x < y || (x == y && is_neg(x)) ? x : y;
}

double fmax(double x, double y)
{
	if (x != x)
		return y;
	if (y != y)
		return x;
	return x > y || (x == y && !is_neg(x)) ? x : y;
}

double fdim(double x, double y)
{
	return x != x || y != y ? x + y : x > y ? x - y : 0;
}

double nextafter(double x, double y)
{
	if (x != x || y != y)
		return x + y;
	if (x == y)
		return y;
	if (x == 0)
		return copysign(from_bits(1), y);
	return from_bits(bits(x) + ((x < y) == (x > 0) ? 1 : -1));
}

/* |x| = m * 2^e, m是整数 (规格化数时恰好53位) */
static u64 int_mant(double x, int *e)
{
	return (u64)(frexp(fabs(x), e) * 9007199254740992.0);
}

/* 精确的取余: 用整数计算 m * 2^k mod n, 每次左移11位。*quo得到商的低几位 */
static double exact_mod(double x, double y, unsigned *quo)
{
	int ex, ey;
	*quo = 0;
	if (!(fabs(x) >= fabs(y)))
		return fabs(x);
	u64 r = int_mant(x, &ex), n = int_mant(y, &ey);
	int k = ex - ey;
	*quo = (unsigned)(r / n);
	r %= n;
	while (k > 0) {
		int s = k < 11 ? k : 11;
		*quo = *quo << s | (unsigned)((r << s) / n);
		r = (r << s) % n;
		k -= s;
	}
	return ldexp((double)r, ey - 53);
}

double fmod(double x, double y)
{
	unsigned quo;
	if (x != x || y != y || is_inf(x) || y == 0)
		return NAN;
	return is_inf(y) ? x : copysign(exact_mod(x, y, &quo), x);
}

double remainder(double x, double y)   /* 商取最近的整数, 一半时取偶数 */
{
	unsigned quo;
	if (x != x || y != y || is_inf(x) || y == 0)
		return NAN;
	if (is_inf(y))
		return x;
	double r = exact_mod(x, y, &quo), b = fabs(y), half = b - r;   /* 比较r与b-r, 不会溢出也没有误差 */
	if (r > half || (r == half && (quo & 1)))
		r = -half;
	return is_neg(x) ? -r : r;
}

/* ================= 双倍精度 ================= */

typedef struct { double h, l; } DD;   /* 值 = h + l, |l| 不超过h的半个最低位 */

static DD dd(double h, double l)
{
	DD r;
	r.h = h;
	r.l = l;
	return r;
}

static DD quick(double a, double b)   /* a + b, 要求 |a| >= |b| */
{
	double s = a + b;
	return dd(s, b - (s - a));
}

static DD two_sum(double a, double b)
{
	double s = a + b, v = s - a;
	return dd(s, (a - (s - v)) + (b - v));
}

/* a * b 的精确值: 把每个数拆成26位的两半 */
static DD two_mul(double a, double b)
{
	double p = a * b, t = 134217729.0 * a, ah = t - (t - a), al = a - ah;
	t = 134217729.0 * b;
	double bh = t - (t - b), bl = b - bh;
	return dd(p, ((ah * bh - p) + ah * bl + al * bh) + al * bl);
}

static DD add(DD a, DD b)
{
	DD s = two_sum(a.h, b.h), t = two_sum(a.l, b.l);
	s = quick(s.h, s.l + t.h);
	return quick(s.h, s.l + t.l);
}

static DD mul(DD a, DD b)
{
	DD p = two_mul(a.h, b.h);
	return quick(p.h, p.l + (a.h * b.l + a.l * b.h));
}

static DD neg(DD a) { return dd(-a.h, -a.l); }
static DD scale(DD a, double k) { return dd(a.h * k, a.l * k); }   /* k是2的幂 */

static DD div(DD a, DD b)
{
	double q = a.h / b.h;
	DD r = add(a, neg(mul(b, dd(q, 0))));
	double q2 = r.h / b.h;
	r = add(r, neg(mul(b, dd(q2, 0))));
	DD s = quick(q, q2);
	return quick(s.h, s.l + r.h / b.h);
}

static DD sqrt_dd(DD a)
{
	double s = __fsqrt_d(a.h);
	if (s == 0)
		return dd(s, 0);
	DD r = add(a, neg(two_mul(s, s)));
	return quick(s, r.h / (2 * s));
}

static const DD PI = {3.141592653589793, 1.2246467991473532e-16};
static const DD PIO2 = {1.5707963267948966, 6.123233995736766e-17};
static const DD LN2 = {0.6931471805599453, 2.3190468138462996e-17};
static const DD INVLN2 = {1.4426950408889634, 2.0355273740931033e-17};
static const DD INVLN10 = {0.4342944819032518, 1.098319650216765e-17};
static const double L1 = 0.6931471806019545, L2 = -4.2009150726810846e-11;   /* ln2 = L1 + L2, L1只有32位 */

double sqrt(double x) { return __fsqrt_d(x); }

double cbrt(double x)
{
	if (x == 0 || x != x || is_inf(x))
		return x;
	int e;
	double m = frexp(fabs(x), &e);   /* 把指数变成3的倍数, 1/8 <= m < 1 */
	while (e % 3)
		m /= 2, e++;
	double y = 0.4 + 0.6 * m;
	for (int i = 0; i < 5; i++)
		y = y - (y * y * y - m) / (3 * y * y);
	DD y3 = mul(two_mul(y, y), dd(y, 0));
	y = y - add(y3, dd(-m, 0)).h / (3 * y * y);
	return copysign(ldexp(y, e / 3), x);
}

double hypot(double x, double y)
{
	if (is_inf(x) || is_inf(y))
		return HUGE_VAL;
	double a = fabs(x), b = fabs(y);
	if (a < b) {
		double t = a;
		a = b;
		b = t;
	}
	if (x != x || y != y || b == 0)
		return a + b;
	int e;
	a = frexp(a, &e);   /* 先缩放, 平方时不会溢出 */
	b = ldexp(b, -e);
	DD s = sqrt_dd(add(two_mul(a, a), b < 1e-100 ? dd(0, 0) : two_mul(b, b)));
	return ldexp(s.h + s.l, e);
}

/* ================= 指数与对数 ================= */

/* e^r - 1, |r| <= 0.35 */
static DD expm1_small(DD r)
{
	double x = r.h, p = 1.0 / 87178291200.0;   /* 1/14! */
	p = p * x + 1.0 / 6227020800.0;
	p = p * x + 1.0 / 479001600.0;
	p = p * x + 1.0 / 39916800.0;
	p = p * x + 1.0 / 3628800.0;
	p = p * x + 1.0 / 362880.0;
	p = p * x + 1.0 / 40320.0;
	p = p * x + 1.0 / 5040.0;
	p = p * x + 1.0 / 720.0;
	p = p * x + 1.0 / 120.0;
	p = p * x + 1.0 / 24.0;
	p = p * x + 1.0 / 6.0;
	p = p * x + 0.5;
	return quick(x, r.l * (1 + x) + x * x * p);
}

/* x = k*ln2 + r */
static DD reduce_ln2(double x, int *k)
{
	double n = rint(x * INVLN2.h);
	*k = (int)n;
	return two_sum(x - n * L1, -n * L2);   /* n不超过11位, n*L1没有误差 */
}

static DD expm1_dd(double x)   /* |x| < 700 */
{
	int k;
	DD m = expm1_small(reduce_ln2(x, &k));
	if (k == 0)
		return m;
	return add(scale(add(dd(1, 0), m), pow2(k)), dd(-1, 0));
}

double exp(double x)
{
	if (x != x)
		return x;
	if (x > 709.79)
		return HUGE_VAL;
	if (x < -745.2)
		return 0;
	int k;
	DD m = expm1_small(reduce_ln2(x, &k)), r = two_sum(1, m.h);
	return ldexp(r.h + (r.l + m.l), k);
}

double exp2(double x)
{
	if (x != x)
		return x;
	if (x >= 1024)
		return HUGE_VAL;
	if (x < -1075)
		return 0;
	double n = rint(x);
	DD m = expm1_small(mul(LN2, dd(x - n, 0))), r = two_sum(1, m.h);
	return ldexp(r.h + (r.l + m.l), (int)n);
}

double expm1(double x)
{
	if (x != x || fabs(x) < 1e-17)
		return x;
	if (x > 100 || x < -40)
		return exp(x) - 1;
	DD r = expm1_dd(x);
	return r.h + r.l;
}

/*
	log(1+f), -0.3 < f < 0.42。令 s = f/(2+f), 则 log(1+f) = 2*(s + s^3/3 + s^5/5 + ...),
	而 2s = f - s*f, 整理成 f - (f^2/2 - s*(f^2/2 + R)), 只有比f小得多的括号部分有舍入误差
*/
static DD log1p_small(DD f)
{
	double x = f.h, s = x / (2 + x), z = s * s, h = x * x / 2, r = 2.0 / 23;
	for (int i = 21; i >= 3; i -= 2)
		r = r * z + 2.0 / i;
	return quick(x, f.l / (1 + x) - (h - s * (h + r * z)));
}

/* log(a), a > 0 */
static DD log_dd(DD a)
{
	int k;
	double m = frexp(a.h, &k);
	if (m < 0.7071067811865476)
		k--;
	/* 除以2^k分两步, 因为k可能超出pow2的范围 */
	double s1 = pow2(-(k / 2)), s2 = pow2(-(k - k / 2));
	DD f = two_sum(a.h * s1 * s2, -1);
	f = log1p_small(quick(f.h, f.l + a.l * s1 * s2));
	return k ? add(add(dd(k * L1, 0), dd(k * L2, 0)), f) : f;
}

/* log的特殊情况; 返回1表示*r就是结果 */
static int log_special(double x, double *r)
{
	if (x != x || x < 0)
		*r = NAN;
	else if (x == 0)
		*r = -HUGE_VAL;
	else if (is_inf(x))
		*r = x;
	else
		return 0;
	return 1;
}

double log(double x)
{
	double v;
	if (log_special(x, &v))
		return v;
	DD r = log_dd(dd(x, 0));
	return r.h + r.l;
}

double log2(double x)
{
	double v;
	int e;
	if (log_special(x, &v))
		return v;
	if (frexp(x, &e) == 0.5)
		return e - 1;   /* 2的幂: 精确 */
	DD r = mul(log_dd(dd(x, 0)), INVLN2);
	return r.h + r.l;
}

double log10(double x)
{
	double v;
	if (log_special(x, &v))
		return v;
	DD r = mul(log_dd(dd(x, 0)), INVLN10);
	return r.h + r.l;
}

static DD log1p_dd(DD u)
{
	if (u.h > -0.29 && u.h < 0.41)
		return log1p_small(u);
	return log_dd(add(dd(1, 0), u));
}

double log1p(double x)
{
	double v;
	if (fabs(x) < 1e-17 || x != x)
		return x;
	if (log_special(1 + x, &v))
		return v;
	DD r = log1p_dd(dd(x, 0));
	return r.h + r.l;
}

/* ---------------- pow ---------------- */

/* e^x = 返回值 * 2^k, 误差约2^-95: x再除以2^8, 级数和平方都用双倍精度 */
static DD exp_precise(DD x, int *k)
{
	double n = rint(x.h * INVLN2.h);
	*k = (int)n;
	DD r = scale(add(x, neg(mul(LN2, dd(n, 0)))), 1.0 / 256), s = r, t = r;
	for (int i = 2; i <= 10; i++) {
		t = div(mul(t, r), dd(i, 0));
		s = add(s, t);
	}
	for (int i = 0; i < 8; i++)          /* (1+s)^2 - 1 = 2s + s^2 */
		s = add(scale(s, 2), mul(s, s));
	return add(dd(1, 0), s);
}

/* 先求近似值y, 再用牛顿法修正: log(x) = y + log(x * e^-y), 最后一项很小 */
static DD log_precise(double x)
{
	int k, j;
	double m = frexp(x, &k);
	if (m < 0.7071067811865476)
		m *= 2, k--;
	DD y = log_dd(dd(m, 0));
	DD p = mul(exp_precise(neg(y), &j), dd(m, 0));
	DD d = add(scale(p, pow2(j)), dd(-1, 0));
	d = quick(d.h, d.l - d.h * d.h / 2);
	return add(mul(LN2, dd(k, 0)), add(y, d));
}

/* m^n 连乘, 结果 = 返回值 * 2^*e */
static double pow_int(double x, int n, int *e)
{
	int k, inv = n < 0;
	double m = frexp(x, &k);
	if (m < 0.7071067811865476)
		m *= 2, k--;
	*e = k * n;
	if (inv)
		n = -n;
	DD r = dd(1, 0), b = dd(m, 0);
	for (; n; n >>= 1) {
		if (n & 1)
			r = mul(r, b);
		b = mul(b, b);
	}
	if (inv)
		r = div(dd(1, 0), r);
	return r.h + r.l;
}

double pow(double x, double y)
{
	if (y == 0 || x == 1)
		return 1;
	if (x != x || y != y)
		return NAN;
	double ax = fabs(x), r;
	int yint = trunc(y) == y, odd = yint && fabs(y) < 9007199254740992.0 && ((long)y & 1), e;
	if (is_inf(y)) {
		if (ax == 1)
			return 1;
		return (ax > 1) == (y > 0) ? HUGE_VAL : 0;
	}
	if (x == 0 || is_inf(x)) {
		r = (x == 0) == (y > 0) ? 0 : HUGE_VAL;
	} else if (x < 0 && !yint) {
		return NAN;
	} else if (yint && fabs(y) <= 256) {
		r = pow_int(ax, (int)y, &e);
		r = ldexp(r, e);
	} else if (ax == 1) {
		r = 1;
	} else if (fabs(y) > 1e20) {
		r = (ax > 1) == (y > 0) ? HUGE_VAL : 0;
	} else {
		DD p = mul(log_precise(ax), dd(y, 0));
		if (p.h > 709.79) {
			r = HUGE_VAL;
		} else if (p.h < -745.2) {
			r = 0;
		} else {
			p = exp_precise(p, &e);
			r = ldexp(p.h + p.l, e);
		}
	}
	return odd && is_neg(x) ? -r : r;
}

/* ================= 三角函数 ================= */

/* 2/pi 的前1280个二进制位 */
static const unsigned two_over_pi[40] = {
	0xa2f9836e, 0x4e441529, 0xfc2757d1, 0xf534ddc0, 0xdb629599, 0x3c439041, 0xfe5163ab, 0xdebbc561,
	0xb7246e3a, 0x424dd2e0, 0x06492eea, 0x09d1921c, 0xfe1deb1c, 0xb129a73e, 0xe88235f5, 0x2ebb4484,
	0xe99c7026, 0xb45f7e41, 0x3991d639, 0x835339f4, 0x9c845f8b, 0xbdf9283b, 0x1ff897ff, 0xde05980f,
	0xef2f118b, 0x5a0a6d1f, 0x6d367ecf, 0x27cb09b7, 0x4f463f66, 0x9e5fea2d, 0x7527bac7, 0xebe5f17b,
	0x3d0739f7, 0x8a5292ea, 0x6bfb5fb1, 0x1f8d5d08, 0x56033046, 0xfc7b6bab, 0xf0cfbc20, 0x9af4361d,
};

/* p是9个32位字组成的整数 (低位在前), 取出从第bit位开始的64位 */
static u64 get64(const unsigned *p, int bit)
{
	int w = bit / 32, s = bit % 32;
	u64 lo = p[w] | (w + 1 < 9 ? (u64)p[w + 1] << 32 : 0), hi = w + 2 < 9 ? p[w + 2] : 0;
	return s ? lo >> s | hi << (64 - s) : lo;
}

/*
	x = n*(pi/2) + r, |r| <= pi/4, 返回r, *quad = n mod 4。
	x = m * 2^e (m是整数), 需要 m * 2^e * (2/pi) 的整数部分的低2位和小数部分。2/pi中与m*2^e相乘后是
	4的倍数的高位可以直接跳过, 从那里开始取224位与m相乘, 小数部分就有190位以上是准确的, 对任意大的x都足够
*/
static DD reduce(double x, int *quad)
{
	*quad = 0;
	if (fabs(x) <= 0.7853981633974483)
		return dd(x, 0);
	int e;
	u64 m = int_mant(x, &e);
	e -= 53;
	int i0 = e >= 2 ? (e - 2) / 32 : 0, frac = 32 * (i0 + 7) - e;
	unsigned p[9];
	for (int i = 0; i < 9; i++)
		p[i] = 0;
	for (int half = 0; half < 2; half++) {
		u64 d = half ? m >> 32 : m & 0xffffffff, carry = 0;
		for (int i = 0; i < 7; i++) {
			carry += d * two_over_pi[i0 + 6 - i] + p[i + half];
			p[i + half] = (unsigned)carry;
			carry >>= 32;
		}
		p[7 + half] = (unsigned)carry;
	}
	int n = (int)(get64(p, frac) & 3), minus = 0;
	u64 hi = get64(p, frac - 64), lo = get64(p, frac - 128);
	if (hi >> 63) {                      /* 小数部分超过一半: 用 小数 - 1 */
		hi = ~hi;
		lo = -lo;
		if (lo == 0)
			hi++;
		minus = 1;
		n++;
	}
	int s = 0;
	while (s < 120 && !(hi >> 63)) {     /* 去掉高位的0, 保留尽量多的有效位 */
		hi = hi << 1 | lo >> 63;
		lo <<= 1;
		s++;
	}
	DD r = quick((double)(hi >> 11 << 11), (double)(hi & 0x7ff) + (double)lo * pow2(-64));
	r = mul(scale(r, pow2(-64 - s)), PIO2);
	if (minus)
		r = neg(r);
	if (x < 0) {
		r = neg(r);
		n = -n;
	}
	*quad = n & 3;
	return r;
}

static DD sin_small(DD r)   /* |r| <= pi/4 */
{
	double x = r.h, z = x * x, p = 1.0 / 355687428096000.0;   /* 1/17! */
	p = p * z - 1.0 / 1307674368000.0;
	p = p * z + 1.0 / 6227020800.0;
	p = p * z - 1.0 / 39916800.0;
	p = p * z + 1.0 / 362880.0;
	p = p * z - 1.0 / 5040.0;
	p = p * z + 1.0 / 120.0;
	p = p * z - 1.0 / 6.0;
	return quick(x, r.l * (1 - z / 2) + x * z * p);
}

static DD cos_small(DD r)
{
	DD z2 = two_mul(r.h, r.h), w = two_sum(1, -z2.h / 2);
	double z = z2.h, p = 1.0 / 6402373705728000.0;            /* 1/18! */
	p = 1.0 / 20922789888000.0 - p * z;
	p = p * z - 1.0 / 87178291200.0;
	p = p * z + 1.0 / 479001600.0;
	p = p * z - 1.0 / 3628800.0;
	p = p * z + 1.0 / 40320.0;
	p = p * z - 1.0 / 720.0;
	p = p * z + 1.0 / 24.0;
	return quick(w.h, w.l - z2.l / 2 - r.h * r.l + z * z * p);
}

static DD sin_shift(double x, int shift)   /* shift: 0是sin, 1是cos */
{
	int q;
	DD r = reduce(x, &q);
	q += shift;
	r = q & 1 ? cos_small(r) : sin_small(r);
	return q & 2 ? neg(r) : r;
}

double sin(double x)
{
	if (x != x || is_inf(x))
		return NAN;
	if (fabs(x) < 1e-9)
		return x;
	DD r = sin_shift(x, 0);
	return r.h + r.l;
}

double cos(double x)
{
	if (x != x || is_inf(x))
		return NAN;
	DD r = sin_shift(x, 1);
	return r.h + r.l;
}

double tan(double x)
{
	if (x != x || is_inf(x))
		return NAN;
	if (fabs(x) < 1e-9)
		return x;
	int q;
	DD r = reduce(x, &q), s = sin_small(r), c = cos_small(r);
	r = q & 1 ? div(neg(c), s) : div(s, c);
	return r.h + r.l;
}

/* atan(i/8) */
static const DD atan_table[9] = {
	{0, 0},
	{0.12435499454676144, -3.1253241424539383e-18},
	{0.24497866312686414, 1.0698755618734451e-17},
	{0.35877067027057225, -2.4623815582638635e-17},
	{0.4636476090008061, 2.2698777452961687e-17},
	{0.5585993153435624, -5.4556305485916264e-18},
	{0.6435011087932844, 1.5834785051444286e-17},
	{0.7188299996216245, -2.1478388444456983e-17},
	{0.7853981633974483, 3.061616997868383e-17},
};

/* atan(x), x >= 0: 取最近的 c = i/8, atan(x) = atan(c) + atan((x-c) / (1+xc)) */
static DD atan_dd(DD x)
{
	if (x.h > 1)
		return add(PIO2, neg(atan_dd(div(dd(1, 0), x))));
	int i = (int)(x.h * 8 + 0.5);
	double c = i / 8.0;
	DD t = x;
	if (i)
		t = div(add(x, dd(-c, 0)), add(dd(1, 0), scale(mul(x, dd(i, 0)), 0.125)));
	double z = t.h * t.h, p = 1.0 / 13;
	p = p * z - 1.0 / 11;
	p = p * z + 1.0 / 9;
	p = p * z - 1.0 / 7;
	p = p * z + 1.0 / 5;
	p = p * z - 1.0 / 3;
	t = quick(t.h, t.l + t.h * z * p);
	return i ? add(atan_table[i], t) : t;
}

double atan(double x)
{
	if (x != x || fabs(x) < 1e-9)
		return x;
	if (fabs(x) > 1e17)
		return copysign(PIO2.h, x);
	DD r = atan_dd(dd(fabs(x), 0));
	return copysign(r.h + r.l, x);
}

double atan2(double y, double x)
{
	if (x != x || y != y)
		return NAN;
	int xn = is_neg(x), ey, ex;
	double r;
	if (y == 0) {
		r = xn ? PI.h : 0;
	} else if (is_inf(x) && is_inf(y)) {
		r = xn ? 3 * PI.h / 4 : PI.h / 4;
	} else if (x == 0 || is_inf(y)) {
		r = PIO2.h;
	} else if (is_inf(x)) {
		r = xn ? PI.h : 0;
	} else {
		double b = frexp(fabs(y), &ey), a = frexp(fabs(x), &ex);
		if (ey - ex > 60) {
			r = PIO2.h;
		} else if (ey - ex < -60) {
			r = xn ? PI.h : ldexp(b / a, ey - ex);
		} else {
			DD q = atan_dd(scale(div(dd(b, 0), dd(a, 0)), pow2(ey - ex)));
			if (xn)
				q = add(PI, neg(q));
			r = q.h + q.l;
		}
	}
	return copysign(r, y);
}

static DD asin_dd(double x)   /* 0 < x < 1: asin(x) = atan(x / sqrt((1-x)(1+x))) */
{
	return atan_dd(div(dd(x, 0), sqrt_dd(mul(two_sum(1, -x), two_sum(1, x)))));
}

double asin(double x)
{
	double a = fabs(x);
	if (!(a <= 1))
		return NAN;
	if (a < 1e-9)
		return x;
	if (a == 1)
		return copysign(PIO2.h, x);
	DD r = asin_dd(a);
	return copysign(r.h + r.l, x);
}

double acos(double x)
{
	double a = fabs(x);
	if (!(a <= 1))
		return NAN;
	if (a == 1)
		return x > 0 ? 0 : PI.h;
	if (a < 1e-18)
		return PIO2.h;
	/* acos(a) = atan(sqrt((1-a)(1+a)) / a), a接近1时也没有相减的损失 */
	DD r = atan_dd(div(sqrt_dd(mul(two_sum(1, -a), two_sum(1, a))), dd(a, 0)));
	if (x < 0)
		r = add(PI, neg(r));
	return r.h + r.l;
}

/* ================= 双曲函数 =================
	都用 e^x-1 和 log(1+x) 表示: x接近0时直接用 e^x 会损失有效位 */

/* e^a / 2, a > 40: 这时e^-a已经小到没有影响, 而e^a即使溢出, 它的一半也可能没有 */
static double exp_half(double a)
{
	if (a > 711)
		return HUGE_VAL;
	int k;
	DD m = expm1_small(reduce_ln2(a, &k)), r = two_sum(1, m.h);
	return ldexp(r.h + (r.l + m.l), k - 1);
}

double sinh(double x)
{
	double a = fabs(x), r;
	if (x != x || a < 1e-9 || is_inf(x))
		return x;
	if (a > 40) {
		r = exp_half(a);
	} else {
		DD m = expm1_dd(a), s = add(m, div(m, add(m, dd(1, 0))));   /* (m + m/(m+1)) / 2 */
		r = (s.h + s.l) / 2;
	}
	return copysign(r, x);
}

double cosh(double x)
{
	double a = fabs(x);
	if (x != x || is_inf(x))
		return a;
	if (a > 40)
		return exp_half(a);
	DD e = add(expm1_dd(a), dd(1, 0)), s = add(e, div(dd(1, 0), e));
	return (s.h + s.l) / 2;
}

double tanh(double x)
{
	double a = fabs(x);
	if (x != x || a < 1e-9)
		return x;
	if (a > 22)
		return copysign(1, x);
	DD m = expm1_dd(2 * a), r = div(m, add(m, dd(2, 0)));
	return copysign(r.h + r.l, x);
}

double asinh(double x)
{
	double a = fabs(x);
	if (x != x || a < 1e-9 || is_inf(x))
		return x;
	DD r;
	if (a > 1e10) {
		r = add(log_dd(dd(a, 0)), LN2);
	} else {   /* log(1 + a + a^2 / (1 + sqrt(1 + a^2))) */
		DD q = two_mul(a, a), s = add(sqrt_dd(add(q, dd(1, 0))), dd(1, 0));
		r = log1p_dd(add(dd(a, 0), div(q, s)));
	}
	return copysign(r.h + r.l, x);
}

double acosh(double x)
{
	if (!(x >= 1))
		return NAN;
	if (is_inf(x))
		return x;
	DD r;
	if (x > 1e10) {
		r = add(log_dd(dd(x, 0)), LN2);
	} else {   /* t = x - 1: log(1 + t + sqrt(2t + t^2)) */
		DD t = two_sum(x, -1);
		r = log1p_dd(add(t, sqrt_dd(add(scale(t, 2), mul(t, t)))));
	}
	return r.h + r.l;
}

double atanh(double x)
{
	double a = fabs(x);
	if (x != x || a < 1e-9)
		return x;
	if (a >= 1)
		return a == 1 ? copysign(HUGE_VAL, x) : NAN;
	DD r = log1p_dd(div(dd(2 * a, 0), two_sum(1, -a)));
	return copysign((r.h + r.l) / 2, x);
}

/* ================= float版本 =================
	用double计算再舍入成float */

#define F1(name) float name##f(float x) { return (float)name(x); }
#define F2(name) float name##f(float x, float y) { return (float)name(x, y); }
F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F2(atan2)
F1(sinh) F1(cosh) F1(tanh) F1(asinh) F1(acosh) F1(atanh)
F1(exp) F1(exp2) F1(expm1) F1(log) F1(log2) F1(log10) F1(log1p)
F2(pow) F1(cbrt) F2(hypot) F1(fabs) F2(fmod) F2(remainder)
F1(floor) F1(ceil) F1(trunc) F1(round) F1(rint) F1(nearbyint)
F2(fmin) F2(fmax) F2(fdim) F2(copysign)

float sqrtf(float x) { return __fsqrt_s(x); }
long lroundf(float x) { return lround(x); }
long lrintf(float x) { return lrint(x); }
float ldexpf(float x, int e) { return (float)ldexp(x, e); }
float scalbnf(float x, int e) { return (float)ldexp(x, e); }
float frexpf(float x, int *e) { return (float)frexp(x, e); }

float modff(float x, float *ip)
{
	double i, f = modf(x, &i);
	*ip = (float)i;
	return (float)f;
}

float nextafterf(float x, float y)
{
	union { float f; unsigned b; } u;
	if (x != x || y != y)
		return x + y;
	if (x == y)
		return y;
	u.f = x;
	if (x == 0)
		u.b = y < 0 ? 0x80000001 : 1;
	else
		u.b += (x < y) == (x > 0) ? 1 : -1;
	return u.f;
}
