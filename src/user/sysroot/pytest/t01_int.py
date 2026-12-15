# 整数: 任意精度、除法与取余的符号、位运算、进制转换
print(2 ** 200, -(3 ** 100))
for a in (7, -7, 10**30, -10**30 - 1):
    for b in (3, -3, 10**12 + 7, -10**12 - 7):
        print(a // b, a % b, divmod(a, b))
print((1 << 100) >> 98, -5 >> 1, -1 >> 100, (-(1 << 70)) >> 3)
x, y = 0xdeadbeefcafebabe1234, -0x1234567890abcdef5678
print(x & y, x | y, x ^ y, ~x, ~y)
print(hex(x), oct(-64), bin(10), hex(-255))
print(int("ff", 16), int("0b101", 0), int("-0x1f", 16), int("  42\n"), int("1_000"), int("zz", 36))
print(pow(3, 1000, 10**9 + 7), pow(3, -1, 7), pow(2, 64), 7 ** 0)
print((4611686018427387903 + 1), -4611686018427387904 - 1, 4611686018427387904 * 2, 4611686018427387904 - 1)
print(4611686018427387903 * 4611686018427387903, -4611686018427387904 * -1)
a = 3 ** 2000
b = 7 ** 900
print(a * b % 1000000007, a // b % 1000000007, (a * b) // a == b, len(str(a * b)))
f = 1
for i in range(1, 60):
    f *= i
print(f, f.bit_length())
print(True + 1, True * 3, 5 == 5.0, 10**20 == 1e20, 2**53 + 1 == float(2**53), 3 < 3.5 < 4)
print(int(1e20), int(-3.99), int(3.99), round(2.5), round(3.5), round(-2.5), round(1234567, -3), round(2.675, 2))
print(10 / 4, 10**25 / 10**24, 1 / 3, -7 / 2, 2**1000 / 2**999)
print(sum(range(101)), sum([0.1] * 10), max(3, 9, 2), min([4, 2, 8]), abs(-10**20))
for s in ("", "abc", "12.5", "0x10", "1__0"):
    try:
        print(int(s))
    except ValueError as e:
        print("ValueError:", e)
for op in (lambda: 1 // 0, lambda: 1 % 0, lambda: 1 / 0, lambda: 1.0 / 0, lambda: 0 ** -1, lambda: 1 << -1, lambda: 1.0 // 0, lambda: 5.0 % 0):
    try:
        op()
    except (ZeroDivisionError, ValueError) as e:
        print(type(e).__name__, e)
