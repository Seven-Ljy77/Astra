# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
# 解释器各方面的速度: python /home/demo/bench.py [倍数], 在CPython上也能运行, 便于对比
import sys
import time

def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)

def loop(n):
    s = 0
    for i in range(n * 400000):
        s = (s + i * 3) & 0xffff
    return s

def floats(n):
    x = y = 0.0
    for i in range(n * 200000):
        x, y = x * 0.5 + y * 0.25 + 1.0, y * 0.5 - x * 0.25
    return round(x, 6)

def sieve(n):
    size = n * 400000
    flags = [True] * size
    for i in range(2, int(size ** 0.5) + 1):
        if flags[i]:
            for j in range(i * i, size, i):
                flags[j] = False
    return sum(flags) - 2

class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def add(self, other):
        return Point(self.x + other.x, self.y + other.y)

def objects(n):
    p, d = Point(0, 0), Point(1, 2)
    for _ in range(n * 80000):
        p = p.add(d)
    return p.x + p.y

def strings(n):
    words = {}
    for i in range(n * 60000):
        w = "w" + str(i % 997)
        words[w] = words.get(w, 0) + 1
    return len(",".join(sorted(words)))

def bigint(n):
    x = 1
    for i in range(1, n * 1500):
        x *= i
    return len(str(x % 10 ** 4000))     # CPython默认不转换超过4300位的整数

def sorting(n):
    x, a = 12345, []
    for _ in range(n * 60000):
        x = (x * 1103515245 + 12345) & 0x7fffffff
        a.append(x)
    a.sort()
    return a[len(a) // 2]

n = int(sys.argv[1]) if len(sys.argv) > 1 else 1
total = 0.0
for name, f in [("calls", lambda n: fib(22 + n)), ("loop", loop), ("float", floats), ("sieve", sieve),
                ("objects", objects), ("strings", strings), ("bigint", bigint), ("sort", sorting)]:
    t = time.perf_counter()
    r = f(n)
    t = time.perf_counter() - t
    total += t
    print(f"{name:<8} {t * 1000:8.1f} ms   result {r}")
print(f"{'total':<8} {total * 1000:8.1f} ms")
