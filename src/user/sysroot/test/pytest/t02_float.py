# 浮点数: 最短表示、格式化、特殊值、数学函数
import math
vals = [0.1, 0.1 + 0.2, 1.0, 1e16, 1e15, 123456789012345680.0, 1e22, 1e23, 5e-324, 2.2250738585072014e-308,
        1.7976931348623157e308, -0.0, 0.0001, 0.00001, 1 / 3, 2 / 3, 100.0, 1e100, 3.14159, 2.5, 1e-7, 123.456]
for v in vals:
    print(v, "%g %e %.3f %.10g" % (v, v, v if abs(v) < 1e50 else 0.0, v), f"{v:.0f}" if v < 1e50 else "-", f"{v:12.4e}|{v:<12.3g}|{v:+.1f}" if v < 1e50 else "-")
inf, nan = float("inf"), float("nan")
print(inf, -inf, nan, inf - inf, nan == nan, inf == inf, inf > 1e308, 1e308 * 10)
print(float("1e-400"), float("1e400"), float(" 12.5 "), float("1_0.5"), float("-.5"), float("5."))
print(float("0.1000000000000000055511151231257827021181583404541015625"), float("9007199254740993"), float("2.2250738585072011e-308"))
print(7.5 // 2, -7.5 // 2, 7.5 % 2, -7.5 % 2, 7.5 % -2, 0.0 / 5, -0.0 // 1, divmod(7.5, 2))
print(2 ** 0.5, 2.0 ** 10, 10 ** -2, (-8.0) ** 3, 0.0 ** 0, 4 ** 0.5)
for x in (0.0, 0.5, 1.0, -1.0, 2.0, 3.0, 10.0, -0.3, 1e-5, 100.0, 1e6):
    print(x, math.sin(x), math.cos(x), math.tan(x), math.atan(x))
    print("   ", math.exp(x) if x < 700 else "-", "%.14g %.14g" % (math.sinh(x) if x < 700 else 0, math.tanh(x)))
    if x > 0:
        print("   ", math.log(x), math.log2(x), math.log10(x), math.sqrt(x), x ** 0.3)
    if -1 <= x <= 1:
        print("   ", math.asin(x), math.acos(x))
print(math.atan2(1, -1), math.atan2(-0.0, -1), math.hypot(3, 4), math.degrees(math.pi), math.radians(180))
print(math.floor(-2.5), math.ceil(-2.5), math.trunc(-2.5), math.floor(1e20), math.fmod(-7, 3), math.modf(-3.25), math.frexp(10.0), math.ldexp(0.5, 5))
print(math.gcd(12, 18), math.lcm(4, 6), math.factorial(30), math.comb(50, 25), math.perm(10, 3), math.isqrt(10**40), math.prod([1, 2, 3, 4]))
print(math.fsum([0.1] * 10), sum([0.1] * 10), math.isclose(0.1 + 0.2, 0.3), math.copysign(3, -0.0), math.log(10**400), math.log(8, 2))
print(*("%.14g" % f(0.3) for f in (math.asinh, math.atanh, math.expm1, math.log1p, math.cosh)), "%.14g" % math.acosh(3), math.expm1(1e-10))
print(round(1.005, 2), round(0.5), round(1.5), round(123.456, -1), round(1e300, 2), round(-0.4), round(5.015, 2))
print((0.75).as_integer_ratio(), (3.0).is_integer(), (0.1).as_integer_ratio())
print(hash(1.0) == hash(1), {1: "a", 1.0: "b", True: "c"})
for f in (lambda: math.sqrt(-1), lambda: math.log(0), lambda: math.exp(1000), lambda: int(nan), lambda: int(inf), lambda: 10.0 ** 400, lambda: float("abc")):
    try:
        print(f())
    except (ValueError, OverflowError) as e:
        print(type(e).__name__, e)
