# 几个完整的小程序
import math, sys
def sieve(n):
    s = [True] * (n + 1); s[0:2] = [False, False]
    for i in range(2, int(n ** 0.5) + 1):
        if s[i]: s[i * i::i] = [False] * len(s[i * i::i])
    return [i for i, p in enumerate(s) if p]
p = sieve(20000); print(len(p), p[-5:])
def pi_digits(n):                      # Machin公式
    unity = 10 ** (n + 10)
    def arctan(x):
        t = s = unity // x; k = 3; sign = -1
        while t: t //= x * x; s += sign * (t // k); k += 2; sign = -sign
        return s
    return 4 * (4 * arctan(5) - arctan(239)) // 10 ** 10
print(pi_digits(300))
def queens(n, row=0, cols=0, d1=0, d2=0):
    if row == n: return 1
    c, free = 0, ~(cols | d1 | d2) & ((1 << n) - 1)
    while free:
        b = free & -free; free ^= b
        c += queens(n, row + 1, cols | b, (d1 | b) << 1, (d2 | b) >> 1)
    return c
print([queens(i) for i in range(1, 8)])
def nbody(steps):
    b = [[0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 39.478], [4.84, -1.16, -0.10, 0.606, 2.81, -0.02, 0.0377], [8.34, 4.12, -0.4, -1.01, 1.82, 0.008, 0.0113]]
    for _ in range(steps):
        for i, p in enumerate(b):
            for q in b[i + 1:]:
                d = [p[k] - q[k] for k in range(3)]; r2 = sum(x * x for x in d); m = 0.01 / (r2 * math.sqrt(r2))
                for k in range(3): p[3 + k] -= d[k] * q[6] * m; q[3 + k] += d[k] * p[6] * m
        for p in b:
            for k in range(3): p[k] += 0.01 * p[3 + k]
    return b
for row in nbody(200): print(row)
def mat(a, b): return [[sum(x * y for x, y in zip(r, c)) for c in zip(*b)] for r in a]
m = [[1, 2], [3, 4]]; r = [[1, 0], [0, 1]]
for _ in range(50): r = mat(r, m)
print(r)
def lev(a, b):
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i]
        for j, cb in enumerate(b, 1): cur.append(min(prev[j] + 1, cur[-1] + 1, prev[j - 1] + (ca != cb)))
        prev = cur
    return prev[-1]
print(lev("kitten sitting", "sitting kitten"))
class Parser:                           # 表达式求值
    def __init__(self, s): self.t = list(s.replace(" ", "")); self.i = 0
    def peek(self): return self.t[self.i] if self.i < len(self.t) else ""
    def eat(self): self.i += 1; return self.t[self.i - 1]
    def expr(self):
        v = self.term()
        while self.peek() in ("+", "-"): v = v + self.term() if self.eat() == "+" else v - self.term()
        return v
    def term(self):
        v = self.atom()
        while self.peek() in ("*", "/"): v = v * self.atom() if self.eat() == "*" else v / self.atom()
        return v
    def atom(self):
        if self.peek() == "(": self.eat(); v = self.expr(); self.eat(); return v
        s = ""
        while self.peek().isdigit() or self.peek() == ".": s += self.eat()
        return float(s)
print(Parser("2 * (3 + 4) - 10 / 4").expr())
def mandel():
    for y in range(-12, 13, 2):
        line = ""
        for x in range(-40, 20):
            a = b = 0.0; n = 0
            while a * a + b * b < 4 and n < 30: a, b = a * a - b * b + x / 20, 2 * a * b + y / 10; n += 1
            line += " .:-=+*#%@"[n // 3 - (n == 30)]
        print(line.rstrip())
mandel()
words = "the quick brown fox jumps over the lazy dog the end".split(); freq = {}
for w in words: freq[w] = freq.get(w, 0) + 1
for w, n in sorted(freq.items(), key=lambda kv: (-kv[1], kv[0]))[:4]: print(f"{w:<6}{n:>3}")
def hanoi(n, a="A", b="B", c="C"): return 0 if n == 0 else hanoi(n - 1, a, c, b) + 1 + hanoi(n - 1, c, b, a)
print(hanoi(10))
e = sum(1 / math.factorial(k) for k in range(20)); print(e, e == math.e, abs(e - math.e) < 1e-15)
print(sys.version_info[0], sys.maxsize, __name__)
