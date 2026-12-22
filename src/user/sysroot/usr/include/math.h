/*
 * math.h: 数学函数 (Astra libc)
 * 函数的实现在 /usr/lib/libm.c, 与Linux上一样要在命令行末尾加 -lm 才会一起编译: gcc prog.c -lm
 * (宏 isnan、fpclassify 等在libc里, 不需要 -lm)
 * 不设置errno: 参数超出定义域时返回NaN, 结果太大时返回无穷大
 */
#ifndef _MATH_H
#define _MATH_H

#define HUGE_VAL  (1.0 / 0.0)
#define HUGE_VALF (1.0f / 0.0f)
#define INFINITY  (1.0f / 0.0f)
#define NAN       (0.0f / 0.0f)

#define M_E        2.7182818284590452354
#define M_LOG2E    1.4426950408889634074
#define M_LOG10E   0.43429448190325182765
#define M_LN2      0.69314718055994530942
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.78539816339744830962
#define M_1_PI     0.31830988618379067154
#define M_2_PI     0.63661977236758134308
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.70710678118654752440

/* 分类: 参数可以是float或double (按大小选择, 因为float的非规格化数转成double后就是规格化数了) */
#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
int __fpclassify(double x);
int __fpclassifyf(float x);
int __signbit(double x);
#define fpclassify(x) (sizeof(x) == sizeof(float) ? __fpclassifyf((float)(x)) : __fpclassify((double)(x)))
#define isnan(x)      (fpclassify(x) == FP_NAN)
#define isinf(x)      (fpclassify(x) == FP_INFINITE)
#define isfinite(x)   (fpclassify(x) > FP_INFINITE)
#define isnormal(x)   (fpclassify(x) == FP_NORMAL)
#define signbit(x)    (__signbit((double)(x)))

/* 每个函数都有double和float (名字加f) 两个版本 */
#define __MATH1(name) double name(double x); float name##f(float x)
#define __MATH2(name) double name(double x, double y); float name##f(float x, float y)

__MATH1(sin);   __MATH1(cos);   __MATH1(tan);
__MATH1(asin);  __MATH1(acos);  __MATH1(atan);  __MATH2(atan2);
__MATH1(sinh);  __MATH1(cosh);  __MATH1(tanh);
__MATH1(asinh); __MATH1(acosh); __MATH1(atanh);
__MATH1(exp);   __MATH1(exp2);  __MATH1(expm1);
__MATH1(log);   __MATH1(log2);  __MATH1(log10); __MATH1(log1p);
__MATH2(pow);   __MATH1(sqrt);  __MATH1(cbrt);  __MATH2(hypot);
__MATH1(fabs);  __MATH2(fmod);  __MATH2(remainder);
__MATH1(floor); __MATH1(ceil);  __MATH1(trunc); __MATH1(round); __MATH1(rint); __MATH1(nearbyint);
__MATH2(fmin);  __MATH2(fmax);  __MATH2(fdim);  __MATH2(copysign); __MATH2(nextafter);

long lround(double x);
long lroundf(float x);
long lrint(double x);
long lrintf(float x);
double ldexp(double x, int e);
float ldexpf(float x, int e);
double scalbn(double x, int e);
float scalbnf(float x, int e);
double frexp(double x, int *e);
float frexpf(float x, int *e);
double modf(double x, double *ip);
float modff(float x, float *ip);
int ilogb(double x);
double logb(double x);

#undef __MATH1
#undef __MATH2

#endif
