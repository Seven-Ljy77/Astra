/* 数学库 (编译时要加 -lm): 预期值来自glibc, 允许相差不超过1个最低位; 取整、取余、开方要求完全相同 */
#include "check.h"
#include <float.h>
#include <math.h>

static long bits(double d) { union { double d; long l; } u; u.d = d; return u.l; }

/* 相差不超过ulps个最低位 */
static void near_(double got, double want, int ulps, const char *expr, int line)
{
	check_count++;
	long diff = bits(got) - bits(want);
	if (got != got ? want == want : diff > ulps || diff < -ulps) {
		check_fails++;
		printf("FAIL %s:%d: %s => %.17g, want %.17g\n", __FILE__, line, expr, got, want);
	}
}
#define NEAR(x, want) near_(x, want, 1, #x, __LINE__)
#define EXACT(x, want) near_(x, want, 0, #x, __LINE__)

int main(void)
{
	NEAR(sin(0.5), 0.479425538604203);
	NEAR(sin(3), 0.1411200080598672);
	NEAR(sin(-100), 0.5063656411097588);
	NEAR(sin(1e22), -0.8522008497671888);
	NEAR(cos(0.5), 0.8775825618903728);
	NEAR(cos(2), -0.4161468365471424);
	NEAR(cos(1e15), -0.5131937377869703);
	NEAR(tan(1), 1.5574077246549023);
	NEAR(tan(1.5707963267948966), 1.633123935319537e+16);
	NEAR(asin(0.3), 0.3046926540153975);
	NEAR(asin(-1), -1.5707963267948966);
	NEAR(acos(0.3), 1.2661036727794992);
	NEAR(acos(-0.999), 3.09686756642106);
	NEAR(atan(0.1), 0.09966865249116204);
	NEAR(atan(-5), -1.373400766945016);
	NEAR(atan2(1,-2), 2.677945044588987);
	NEAR(atan2(-3,-4), -2.498091544796509);
	NEAR(sinh(0.1), 0.10016675001984403);
	NEAR(sinh(5), 74.20321057778875);
	NEAR(cosh(2), 3.7621956910836314);
	NEAR(tanh(0.5), 0.46211715726000974);
	NEAR(asinh(0.2), 0.19869011034924142);
	NEAR(acosh(1.5), 0.9624236501192069);
	NEAR(atanh(0.9), 1.4722194895832204);
	NEAR(exp(1), 2.718281828459045);
	NEAR(exp(-700.5), 5.980196118639791e-305);
	NEAR(exp(709.7), 1.6549840276802644e+308);
	NEAR(expm1(1e-5), 1.0000050000166668e-05);
	NEAR(log(2), 0.6931471805599453);
	NEAR(log(1e-310), -713.8013788281542);
	NEAR(log(1.0001), 9.999500033329732e-05);
	NEAR(log2(10), 3.321928094887362);
	NEAR(log10(2), 0.3010299956639812);
	NEAR(log1p(1e-10), 9.999999999500001e-11);
	NEAR(pow(2,0.5), 1.4142135623730951);
	NEAR(pow(1.0000001,1e7), 2.7182816941320818);
	NEAR(pow(10,-5), 1e-05);
	NEAR(pow(-3,5), -243.0);
	NEAR(pow(0.3,-100.7), 4.507021706768769e+52);
	NEAR(hypot(3e200,4e200), 4.9999999999999995e+200);
	EXACT(sqrt(2), 1.4142135623730951);
	EXACT(sqrt(1e-320), 9.99994433575849e-161);
	EXACT(pow(2,-1074), 5e-324);
	EXACT(pow(7,10), 282475249.0);
	EXACT(log2(1024), 10.0);
	EXACT(fmod(1e20,3), 1.0);
	EXACT(fmod(-7.5,2), -1.5);
	EXACT(remainder(7,2), -1.0);
	EXACT(remainder(5,2), 1.0);
	EXACT(copysign(3,-0.0), -3.0);
	EXACT(hypot(3,4), 5.0);
	EXACT(floor(-2.5), -3);
	EXACT(ceil(-2.5), -2);
	EXACT(ceil(0.1), 1);
	EXACT(trunc(-2.9), -2);
	EXACT(round(2.5), 3);
	EXACT(round(-0.5), -1);
	EXACT(round(0.49999999999999994), 0);
	EXACT(rint(2.5), 2);
	EXACT(rint(3.5), 4);
	EXACT(fmin(1, NAN), 1);
	EXACT(fmax(-1, 2), 2);
	EXACT(fabs(-1.5), 1.5);
	NEAR(cbrt(27), 3);
	NEAR(cbrt(-1e-300), -1e-100);
	EXACT(exp2(10), 1024);
	EXACT(nextafter(1, 2), 1.0000000000000002);
	EXACT(fdim(5, 3), 2);
	EXACT(pow(0, -1), INFINITY);
	EXACT(pow(-8, 1.0 / 3), NAN);
	EXACT(pow(NAN, 0), 1);
	/* 恒等式 */
	int bad = 0;
	for (double x = -20; x < 20; x += 0.37) {
		double s = sin(x), c = cos(x);
		bad += fabs(s * s + c * c - 1) > 4 * DBL_EPSILON;
		bad += fabs(log(exp(x)) - x) > 1e-14;
		bad += fabs(atan2(s, c) - remainder(x, 2 * M_PI)) > 1e-14;
		bad += floor(x) > x || ceil(x) < x || trunc(x) + (x - trunc(x)) != x;
		bad += cbrt(x * x * x) - x > 1e-14 || pow(fabs(x), 0.5) != sqrt(fabs(x));
	}
	CHECK(bad, 0);
	for (int i = 0; i <= 22; i++)
		bad += log10(pow(10, i)) != i;
	CHECK(bad, 0);
	int e;
	double ip;
	EXACT(frexp(10, &e), 0.625);
	CHECK(e, 4);
	EXACT(modf(-3.75, &ip), -0.75);
	EXACT(ip, -3);
	EXACT(ldexp(1.5, -1074), 2 * DBL_TRUE_MIN);
	CHECK(lround(-2.5), -3);
	CHECK(lrint(2.5), 2);
	CHECK(fpclassify(1e-310), FP_SUBNORMAL);
	CHECK(fpclassify(1e-40f), FP_SUBNORMAL);
	CHECK(isnan(sqrt(-1)) && isnan(log(-1)) && isinf(log(0)) && isinf(exp(1000)) && signbit(-0.0), 1);
	float f = sqrtf(2), g = sinf(1);
	CHECK(f == 1.41421356f && g == 0.841470985f && powf(2, 0.5f) == f, 1);
	DONE();
}
