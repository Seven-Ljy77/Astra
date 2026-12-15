/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: 参数缩减与级数展开是公开的数值方法; 没有使用任何数学库的代码。
 */
/*
	数学函数: 用户程序不链接libm, 这里自己实现

	方法: 先用恒等式把参数缩小到很小的范围, 再用泰勒级数。中间结果用"双倍精度"(两个double之和,
	约106位)保存, 所以最后舍入成double时误差通常不超过1个最低位, 大多数结果与C库完全相同。
*/
#include "py.h"

uint64_t dbits(double d)
{
	union { double d; uint64_t b; } u = {.d = d};
	return u.b;
}

double dfrom(uint64_t b)
{
	union { uint64_t b; double d; } u = {.b = b};
	return u.d;
}

bool is_nan(double d) { return d != d; }
bool is_inf(double d) { return (dbits(d) & ~(1ull << 63)) == 0x7ff0000000000000ull; }
double f_fabs(double x) { return dfrom(dbits(x) & ~(1ull << 63)); }

double f_trunc(double x)
{
	if (is_nan(x) || f_fabs(x) >= 4503599627370496.0) // 2^52以上没有小数部分
		return x;
	double t = (double)(int64_t)x;
	return t == 0 && dbits(x) >> 63 ? -0.0 : t;
}

double f_floor(double x)
{
	double t = f_trunc(x);
	return t > x ? t - 1 : t;
}

double f_ceil(double x)
{
	double t = f_trunc(x);
	return t < x ? t + 1 : t;
}

double f_ldexp(double m, int e)
{
	while (e > 1000)
		m *= dfrom(2023ull << 52), e -= 1000;     // 2^1000
	while (e < -1000) {
		/* 分两步会在非规格化数上舍入两次: 先把指数变成结果附近的, 最后一步才舍入 */
		if (e < -2200)
			return m * 0;
		m *= dfrom(23ull << 52), e += 1000;       // 2^-1000
	}
	if (e < -1022)
		return m * dfrom(1ull << 52) * dfrom((uint64_t)(e + 1022 + 1023) << 52);
	return m * dfrom((uint64_t)(e + 1023) << 52);
}

/* x = m * 2^e, 0.5 <= |m| < 1 */
double f_frexp(double x, int *e)
{
	*e = 0;
	if (x == 0 || is_nan(x) || is_inf(x))
		return x;
	int k = (int)(dbits(x) >> 52 & 0x7ff);
	if (k == 0) {
		x *= 18014398509481984.0; // 2^54
		k = (int)(dbits(x) >> 52 & 0x7ff) - 54;
	}
	*e = k - 1022;
	return dfrom((dbits(x) & ~(0x7ffull << 52)) | 1022ull << 52);
}

double f_sqrt(double x) // 硬件指令, 正确舍入
{
#ifdef __riscv
	asm("fsqrt.d %0, %1" : "=f"(x) : "f"(x));
#else
	asm("sqrtsd %1, %0" : "=x"(x) : "x"(x));
#endif
	return x;
}

/* 精确的取余: 每次减去y的2的幂倍, 没有舍入误差 */
double f_fmod(double x, double y)
{
	if (is_nan(x) || is_nan(y) || is_inf(x) || y == 0)
		return dfrom(0x7ff8000000000000ull);
	if (is_inf(y) || x == 0)
		return x;
	double a = f_fabs(x), b = f_fabs(y);
	int ea, eb;
	f_frexp(a, &ea);
	f_frexp(b, &eb);
	for (int k = ea - eb; k >= 0; k--) {
		double t = f_ldexp(b, k);
		if (t <= a)
			a -= t;
	}
	return dbits(x) >> 63 ? -a : a;
}

/* ---------------- 双倍精度 ---------------- */

typedef struct DD { double h, l; } DD;

static DD two_sum(double a, double b)
{
	double s = a + b, v = s - a;
	return (DD){s, (a - (s - v)) + (b - v)};
}

static DD quick(double a, double b) // |a| >= |b|
{
	double s = a + b;
	return (DD){s, b - (s - a)};
}

static DD two_mul(double a, double b)
{
	double p = a * b, t = 134217729.0 * a, ah = t - (t - a), al = a - ah;
	t = 134217729.0 * b;
	double bh = t - (t - b), bl = b - bh;
	return (DD){p, ((ah * bh - p) + ah * bl + al * bh) + al * bl};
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

static DD neg_dd(DD a) { return (DD){-a.h, -a.l}; }

static DD mul_d(DD a, double b) { return mul(a, (DD){b, 0}); }

static DD div_dd(DD a, DD b)
{
	double q = a.h / b.h;
	DD r = add(a, neg_dd(mul_d(b, q)));
	double q2 = r.h / b.h;
	r = add(r, neg_dd(mul_d(b, q2)));
	DD s = quick(q, q2);
	return add(s, (DD){r.h / b.h, 0});
}

static const DD PI = {3.141592653589793116e+00, 1.224646799147353207e-16};
static const DD LN2 = {6.931471805599452862e-01, 2.319046813846299558e-17};
static const DD LN10 = {2.302585092994045901e+00, -2.170756223382249351e-16};

/* exp: x = k*ln2 + r, 再把r除以2^8, 用级数后平方8次; 结果 = *k个2相乘 * 返回值 */
static DD exp_dd(DD x, int *k)
{
	double n = f_floor(x.h / LN2.h + 0.5);
	*k = (int)n;
	DD r = add(x, neg_dd(mul_d(LN2, n)));
	r.h /= 256, r.l /= 256;
	DD s = {0, 0}, t = r;           // s = exp(r) - 1, 减去1可以保留更多有效位
	for (int i = 2; i <= 12; i++) {
		s = add(s, t);
		t = div_dd(mul(t, r), (DD){i, 0});
	}
	for (int i = 0; i < 8; i++)     // (1+s)^2 - 1 = 2s + s^2
		s = add((DD){2 * s.h, 2 * s.l}, mul(s, s));
	return add(s, (DD){1, 0});
}

static double finish_exp(DD x)
{
	if (x.h > 709.79)
		return 1e308 * 10;
	if (x.h < -745.2)
		return 0;
	int k;
	DD e = exp_dd(x, &k);
	return f_ldexp(e.h + e.l, k);
}

double f_exp(double x)
{
	if (is_nan(x))
		return x;
	return finish_exp((DD){x, 0});
}

/* log: 先用级数求近似值y, 再用牛顿法修正一次 y + (x - e^y) / e^y */
static DD log_dd(double x)
{
	int e;
	double m = f_frexp(x, &e);
	if (m < 0.7071067811865476)
		m *= 2, e--;
	double z = (m - 1) / (m + 1), z2 = z * z, s = 0;
	for (int i = 41; i >= 1; i -= 2)
		s = s * z2 + 1.0 / i;
	double y = 2 * z * s;
	int k;
	DD p = exp_dd((DD){-y, 0}, &k);  // e^-y
	p.h = f_ldexp(p.h, k), p.l = f_ldexp(p.l, k);
	DD d = add(mul_d(p, m), (DD){-1, 0}); // m * e^-y - 1, 很小
	DD corr = add(d, (DD){-d.h * d.h / 2, 0});
	return add(add(mul_d(LN2, e), (DD){y, 0}), corr);
}

double f_log(double x)
{
	if (is_nan(x) || x < 0)
		return dfrom(0x7ff8000000000000ull);
	if (x == 0)
		return -1e308 * 10;
	if (is_inf(x))
		return x;
	DD r = log_dd(x);
	return r.h + r.l;
}

double f_log2(double x)
{
	int e;
	double m = f_frexp(x, &e);
	if (m == 0.5)
		return e - 1; // 2的幂: 精确
	if (!(x > 0) || is_inf(x))
		return f_log(x);
	DD r = div_dd(log_dd(x), LN2);
	return r.h + r.l;
}

double f_log10(double x)
{
	if (!(x > 0) || is_inf(x))
		return f_log(x);
	DD r = div_dd(log_dd(x), LN10);
	return r.h + r.l;
}

double f_pow(double x, double y)
{
	if (y == 0 || x == 1)
		return 1;
	if (is_nan(x) || is_nan(y))
		return dfrom(0x7ff8000000000000ull);
	double inf = 1e308 * 10, ax = f_fabs(x);
	bool yint = f_trunc(y) == y, odd = yint && f_fabs(y) < 9007199254740992.0 && ((int64_t)y & 1);
	if (is_inf(y)) {
		if (ax == 1)
			return 1;
		return (ax > 1) == (y > 0) ? inf : 0;
	}
	double r;
	if (x == 0 || is_inf(x)) {
		r = (x == 0) == (y > 0) ? 0 : inf;
	} else {
		if (x < 0 && !yint)
			return dfrom(0x7ff8000000000000ull);
		r = finish_exp(mul_d(log_dd(ax), y));
		/* 结果是整数且不大时可以精确算出 (例如 3.0 ** 4): 直接连乘 */
		if (yint && y > 0 && y <= 64 && r < 9007199254740992.0 && f_trunc(ax) == ax) {
			r = 1;
			for (int i = 0; i < (int)y; i++)
				r *= ax;
		}
	}
	return odd && dbits(x) >> 63 ? -r : r;
}

/* ---------------- 三角函数 ---------------- */

/*
	x = n * (pi/2) + r, |r| <= pi/4。|x|很大时用整数做: x是 m*2^e, 用2/pi的大整数近似乘以m, 只保留
	对4取模的整数部分和小数部分, 所以任意大的参数都有足够的精度
*/
static DD reduce(double x, int *quad)
{
	if (f_fabs(x) < 1e5) {
		/* pi/2拆成三段, 前两段各33位, 与n相乘没有误差 */
		static const double p1 = 1.57079632673412561417e+00, p2 = 6.07710050630396597660e-11,
			p3 = 2.02226624879595063154e-21;
		double n = f_floor(x / 1.5707963267948966 + 0.5);
		*quad = (int)((int64_t)n & 3);
		DD r = two_sum(x, -n * p1);
		r = add(r, (DD){-n * p2, 0});
		return add(r, neg_dd(two_mul(n, p3)));
	}
	/* 2/pi的前1200个二进制位: 用整数算出来 (Machin公式), 只算一次 */
	enum { BITS = 1280 };
	static Val two_over_pi;
	static bool rooted;
	if (!rooted) {
		rooted = true;
		gc_root(&two_over_pi, sizeof(two_over_pi));
		Val one = int_shift(SM(1), SM(BITS + 64), true), pi = SM(0), q, r;
		static const int coef[2][2] = {{16, 5}, {-4, 239}};
		for (int k = 0; k < 2; k++) {
			Val t;
			int_divmod(int_mul(one, SM(coef[k][0] < 0 ? -coef[k][0] : coef[k][0])), SM(coef[k][1]), &t, &r);
			for (int i = 1; t != SM(0); i += 2) {
				int_divmod(t, SM(i), &q, &r);
				pi = ((i / 2) % 2 == 0) == (coef[k][0] > 0) ? int_add(pi, q) : int_sub(pi, q);
				int_divmod(t, SM(coef[k][1] * coef[k][1]), &t, &r);
			}
		}
		int_divmod(int_shift(one, SM(BITS + 1), true), pi, &two_over_pi, &r); // 2^(BITS) * 2/pi
	}
	int e;
	double m = f_frexp(f_fabs(x), &e); // |x| = m * 2^e
	Val p = int_mul(mk_int((int64_t)(m * 9007199254740992.0)), two_over_pi); // 2^(53-e+BITS) * |x|*2/pi
	int fb = 53 - e + BITS;
	/* 保留整数部分的低2位和128位小数 */
	p = int_shift(p, SM(fb - 128), false);
	p = int_bits('&', p, int_sub(int_shift(SM(1), SM(130), true), SM(1)));
	int64_t n = SMV(int_shift(p, SM(128), false));
	Val frac = int_bits('&', p, int_sub(int_shift(SM(1), SM(128), true), SM(1)));
	if (int_cmp(frac, int_shift(SM(1), SM(127), true)) > 0) {
		frac = int_sub(frac, int_shift(SM(1), SM(128), true));
		n++;
	}
	double h = int_double(frac);
	double l = int_double(int_sub(frac, int_from_double(h)));
	DD r = mul((DD){f_ldexp(h, -128), f_ldexp(l, -128)}, (DD){PI.h / 2, PI.l / 2});
	if (x < 0)
		r = neg_dd(r), n = -n;
	*quad = (int)(n & 3);
	return r;
}

static DD sin_dd(DD x)
{
	DD x2 = mul(x, x), t = x, s = x;
	for (int i = 1; i < 14; i++) {
		t = div_dd(mul(t, x2), (DD){-(2.0 * i) * (2 * i + 1), 0});
		s = add(s, t);
	}
	return s;
}

static DD cos_dd(DD x)
{
	DD x2 = mul(x, x), t = {1, 0}, s = t;
	for (int i = 1; i < 14; i++) {
		t = div_dd(mul(t, x2), (DD){-(2.0 * i - 1) * (2 * i), 0});
		s = add(s, t);
	}
	return s;
}

static DD sin_cos(double x, int shift) // shift: 0是sin, 1是cos
{
	int q;
	DD r = reduce(x, &q);
	q = (q + shift) & 3;
	r = q & 1 ? cos_dd(r) : sin_dd(r);
	return q & 2 ? neg_dd(r) : r;
}

double f_sin(double x)
{
	if (is_nan(x) || is_inf(x))
		return dfrom(0x7ff8000000000000ull);
	if (f_fabs(x) < 1e-8)
		return x;
	DD r = sin_cos(x, 0);
	return r.h + r.l;
}

double f_cos(double x)
{
	if (is_nan(x) || is_inf(x))
		return dfrom(0x7ff8000000000000ull);
	DD r = sin_cos(x, 1);
	return r.h + r.l;
}

double f_tan(double x)
{
	if (is_nan(x) || is_inf(x))
		return dfrom(0x7ff8000000000000ull);
	if (f_fabs(x) < 1e-8)
		return x;
	DD r = div_dd(sin_cos(x, 0), sin_cos(x, 1));
	return r.h + r.l;
}

/* atan: 先用级数求近似值y, 再修正: atan(x) = y + atan((x - tan y) / (1 + x tan y)), 最后一项很小 */
static DD atan_dd(DD x) // |x| <= 1
{
	double v = x.h, z = v;
	int k = 0;
	for (; f_fabs(z) > 0.1; k++)     // atan(z) = 2 atan(z / (1 + sqrt(1 + z^2)))
		z = z / (1 + f_sqrt(1 + z * z));
	double z2 = z * z, s = 0;
	for (int i = 21; i >= 1; i -= 2)
		s = 1.0 / i - s * z2;
	DD y = {z * s * (1 << k), 0};
	DD sn = sin_dd(y), cn = cos_dd(y);
	DD d = div_dd(add(mul(x, cn), neg_dd(sn)), add(cn, mul(x, sn)));
	return add(y, add(d, (DD){-d.h * d.h * d.h / 3, 0}));
}

static DD atan_full(DD x)
{
	if (f_fabs(x.h) <= 1)
		return atan_dd(x);
	DD r = atan_dd(div_dd((DD){1, 0}, x));
	DD half = {x.h > 0 ? PI.h / 2 : -PI.h / 2, x.h > 0 ? PI.l / 2 : -PI.l / 2};
	return add(half, neg_dd(r));
}

double f_atan(double x)
{
	if (is_nan(x) || f_fabs(x) < 1e-8)
		return x;
	if (f_fabs(x) > 1e17)
		return x > 0 ? PI.h / 2 : -PI.h / 2;
	DD r = atan_full((DD){x, 0});
	return r.h + r.l;
}

double f_atan2(double y, double x)
{
	if (is_nan(x) || is_nan(y))
		return dfrom(0x7ff8000000000000ull);
	bool yn = dbits(y) >> 63, xn = dbits(x) >> 63;
	double r;
	if (y == 0)
		r = xn ? PI.h : 0;
	else if (is_inf(x) && is_inf(y))
		r = xn ? 3 * PI.h / 4 : PI.h / 4;
	else if (x == 0 || is_inf(y))
		r = PI.h / 2;
	else if (is_inf(x))
		r = xn ? PI.h : 0;
	else {
		int ey, ex;
		f_frexp(y, &ey);
		f_frexp(x, &ex);
		if (ey - ex > 60) {
			r = PI.h / 2;
		} else if (ey - ex < -1000) {
			r = xn ? PI.h : f_fabs(y) / f_fabs(x);
		} else {
			DD q = div_dd((DD){f_ldexp(f_fabs(y), -ey), 0}, (DD){f_ldexp(f_fabs(x), -ex), 0});
			q.h = f_ldexp(q.h, ey - ex), q.l = f_ldexp(q.l, ey - ex);
			DD a = atan_full(q);
			if (xn)
				a = add(PI, neg_dd(a));
			r = a.h + a.l;
		}
	}
	return yn ? -r : r;
}

double f_asin(double x)
{
	if (is_nan(x) || f_fabs(x) > 1)
		return dfrom(0x7ff8000000000000ull);
	if (f_fabs(x) == 1)
		return x * (PI.h / 2);
	/* asin(x) = atan(x / sqrt(1 - x^2)) */
	DD c = add((DD){1, 0}, neg_dd(two_mul(x, x)));
	double s = f_sqrt(c.h);
	DD sq = add((DD){s, 0}, (DD){add(c, neg_dd(two_mul(s, s))).h / (2 * s), 0});
	DD r = atan_full(div_dd((DD){x, 0}, sq));
	return r.h + r.l;
}

double f_acos(double x)
{
	if (is_nan(x) || f_fabs(x) > 1)
		return dfrom(0x7ff8000000000000ull);
	if (x == 1)
		return 0;
	if (x == -1)
		return PI.h;
	DD c = add((DD){1, 0}, neg_dd(two_mul(x, x)));
	double s = f_sqrt(c.h);
	DD sq = add((DD){s, 0}, (DD){add(c, neg_dd(two_mul(s, s))).h / (2 * s), 0});
	DD r;
	if (x == 0)
		r = (DD){PI.h / 2, PI.l / 2};
	else {
		r = atan_full(div_dd(sq, (DD){x, 0}));
		if (x < 0)
			r = add(r, PI);
	}
	return r.h + r.l;
}

/* ---------------- 双曲函数 ----------------
	全部用 e^x-1 和 log(1+x) 表示: x接近0时, 直接用 e^x 会损失有效位
*/

static DD expm1_dd(double x)
{
	if (f_fabs(x) < 0.3) { // 这时k为0, 级数直接求 e^x - 1
		DD r = {x / 256, 0}, s = {0, 0}, t = r;
		for (int i = 2; i <= 12; i++) {
			s = add(s, t);
			t = div_dd(mul(t, r), (DD){i, 0});
		}
		for (int i = 0; i < 8; i++)
			s = add((DD){2 * s.h, 2 * s.l}, mul(s, s));
		return s;
	}
	int k;
	DD e = exp_dd((DD){x, 0}, &k);
	e.h = f_ldexp(e.h, k), e.l = f_ldexp(e.l, k);
	return add(e, (DD){-1, 0});
}

/* log(1+u): 近似值y加一次牛顿修正 */
static DD log1p_dd(DD u)
{
	double v = 1 + u.h, y = v == 1 ? u.h : f_log(v) * (u.h / (v - 1));
	DD e = expm1_dd(y), d = div_dd(add(u, neg_dd(e)), add(e, (DD){1, 0}));
	return add((DD){y, 0}, add(d, (DD){-d.h * d.h / 2, 0}));
}

static DD sqrt_dd(DD a)
{
	double s = f_sqrt(a.h);
	DD r = add(a, neg_dd(two_mul(s, s)));
	return quick(s, r.h / (2 * s));
}

static bool tiny(double x) { return f_fabs(x) < 1e-9 || is_nan(x); } // 级数的第二项小于半个ulp时结果就是x

double f_expm1(double x)
{
	if (is_nan(x) || f_fabs(x) < 1e-17)
		return x;
	if (x > 700 || x < -40)
		return f_exp(x) - 1;
	DD r = expm1_dd(x);
	return r.h + r.l;
}

double f_log1p(double x)
{
	if (is_nan(x) || f_fabs(x) < 1e-17 || is_inf(x))
		return x;
	DD r = log1p_dd((DD){x, 0});
	return r.h + r.l;
}

double f_sinh(double x)
{
	if (tiny(x) || is_inf(x))
		return x;
	double a = f_fabs(x), r;
	if (a > 40) {
		int k;
		DD e = exp_dd((DD){a, 0}, &k);
		r = a > 711 ? 1e308 * 10 : f_ldexp(e.h + e.l, k - 1);
	} else {
		DD m = expm1_dd(a), s = add(m, div_dd(m, add(m, (DD){1, 0}))); // (m + m/(m+1)) / 2
		r = (s.h + s.l) / 2;
	}
	return x < 0 ? -r : r;
}

double f_cosh(double x)
{
	double a = f_fabs(x);
	if (is_nan(x) || is_inf(x))
		return a;
	if (a > 40)
		return f_sinh(a);
	DD e = add(expm1_dd(a), (DD){1, 0}), s = add(e, div_dd((DD){1, 0}, e));
	return (s.h + s.l) / 2;
}

double f_tanh(double x)
{
	if (tiny(x))
		return x;
	if (f_fabs(x) > 22)
		return x > 0 ? 1 : -1;
	DD m = expm1_dd(2 * f_fabs(x)), r = div_dd(m, add(m, (DD){2, 0}));
	return x < 0 ? -(r.h + r.l) : r.h + r.l;
}

double f_asinh(double x)
{
	if (tiny(x) || is_inf(x))
		return x;
	double a = f_fabs(x), v;
	if (a > 1e8) {
		DD r = add(log_dd(a), LN2);
		v = r.h + r.l;
	} else { // log(1 + a + a^2 / (1 + sqrt(1 + a^2)))
		DD q = two_mul(a, a), s = add(sqrt_dd(add(q, (DD){1, 0})), (DD){1, 0});
		DD r = log1p_dd(add((DD){a, 0}, div_dd(q, s)));
		v = r.h + r.l;
	}
	return x < 0 ? -v : v;
}

double f_acosh(double x)
{
	if (is_nan(x) || x < 1)
		return dfrom(0x7ff8000000000000ull);
	if (x == 1 || is_inf(x))
		return x == 1 ? 0 : x;
	DD r;
	if (x > 1e8) {
		r = add(log_dd(x), LN2);
	} else { // t = x - 1: log(1 + t + sqrt(2t + t^2))
		DD t = two_sum(x, -1);
		r = log1p_dd(add(t, sqrt_dd(add((DD){2 * t.h, 2 * t.l}, mul(t, t)))));
	}
	return r.h + r.l;
}

double f_atanh(double x)
{
	if (tiny(x))
		return x;
	double a = f_fabs(x);
	DD r = log1p_dd(div_dd((DD){2 * a, 0}, two_sum(1, -a)));
	return x < 0 ? -(r.h + r.l) / 2 : (r.h + r.l) / 2;
}
