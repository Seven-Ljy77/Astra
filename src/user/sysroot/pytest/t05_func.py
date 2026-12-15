# 函数: 参数、闭包、装饰器、递归、生成器
def f(a, b=2, *args, c, d=4, **kw):
    return a, b, args, c, d, kw
print(f(1, c=3), f(1, 2, 3, 4, c=5, e=6), f(*[1, 2, 3], **{"c": 1, "z": 2}), f(b=1, a=2, c=3))
def g(a, b, /, c, *, d=0): return a + b + c + d
print(g(1, 2, 3), g(1, 2, c=3, d=4))
def deflt(x, acc=[]):
    acc.append(x); return acc
print(deflt(1), deflt(2))
def errors():
    for call in (lambda: g(1), lambda: g(1, 2, 3, 4), lambda: g(a=1, b=2, c=3), lambda: f(1), lambda: f(), lambda: g(1, 2, 3, x=1), lambda: g(1, 2, 3, c=3), lambda: deflt(), lambda: deflt(1, 2, 3), lambda: (lambda: 0)(1), lambda: len(), lambda: len(1, 2), lambda: undefined_name):
        try:
            print(call())
        except (TypeError, NameError) as e:
            print(type(e).__name__, e)
errors()
def counter():
    n = 0
    def inc(k=1):
        nonlocal n
        n += k
        return n
    def get(): return n
    return inc, get
inc, get = counter(); inc(); inc(5); print(get())
fs = [lambda: i for i in range(3)]; print([h() for h in fs]); fs = [lambda i=i: i for i in range(3)]; print([h() for h in fs])
total = 0
def use_global():
    global total
    total += 10
use_global(); print(total)
def local_error():
    try:
        print(total2)
        total2 = 1
    except UnboundLocalError as e:
        print(e)
total2 = 5; local_error()
def deco(prefix):
    def wrap(fn):
        def inner(*a, **k):
            print(prefix, fn.__name__, a, k)
            return fn(*a, **k)
        return inner
    return wrap
@deco("call")
@deco("in")
def add(a, b=1):
    "doc string"
    return a + b
print(add(2, b=3), add.__name__)
def fib(n): return n if n < 2 else fib(n - 1) + fib(n - 2)
print(fib(18))
def deep(n): return 0 if n == 0 else 1 + deep(n - 1)
print(deep(900))
def forever(n): return forever(n + 1)
try:
    forever(0)
except RecursionError as e:
    print("RecursionError", e)
def gen(n):
    try:
        for i in range(n):
            got = yield i
            if got: print("got", got)
    finally:
        print("gen closed")
    return "done"
it = gen(3); print(next(it), it.send("hello"), next(it))
try:
    next(it)
except StopIteration as e:
    print("stop", e.value)
it = gen(5); next(it); it.close(); print(list(it), next(it, "default"))
def outer():
    r = yield from gen(2)
    print("inner returned", r)
    yield from "ab"
    yield from [1, 2]
print(list(outer()))
def thrower():
    while True:
        try:
            yield 1
        except ValueError as e:
            print("caught", e); yield 2
t = thrower(); next(t); print(t.throw(ValueError("boom")), next(t))
try:
    t.throw(KeyError("k"))
except KeyError as e:
    print("KeyError", e)
def primes():
    n, seen = 2, []
    while True:
        if all(n % p for p in seen):
            seen.append(n); yield n
        n += 1
pg = primes(); print([next(pg) for _ in range(15)])
print(sum(x * x for x in range(10)), max((len(w), w) for w in ["a", "bbb", "cc"]), list(x for x in range(3)))
if (n := len("walrus")) > 5: print("n is", n)
print([y := 1, y + 1, y ** 2], [last := v for v in range(4)], last)
print((lambda *a, **k: (a, k))(1, x=2), (lambda x, y=5: x * y)(3))
def tree(n):
    if n:
        yield from tree(n - 1); yield n; yield from tree(n - 1)
print(list(tree(4)))
def nested():
    x = 1
    class A:
        y = x + 1
        def m(self): return x + self.y
    return A().m(), [x + k for k in range(3)]
print(nested())
def star(**kw): return sorted(kw.items())
print(star(**{"a": 1}, **{"b": 2}, c=3))
try:
    star(**{"a": 1}, **{"a": 2})
except TypeError as e:
    print("TypeError")
def gen_stop():
    yield 1
    raise StopIteration("x")
try:
    list(gen_stop())
except RuntimeError as e:
    print(e)
print(eval("1 + 2 * 3"), eval("[a for a in range(3)]"), eval("x + 1", {"x": 10}))
ns = {}; exec("def sq(x):\n    return x * x\nr = sq(7)", ns); print(ns["r"])
a = [0, 1, 2]; i = 0
i, a[i] = 1, 9; print(i, a)                # 从左到右赋值: a[i]用的是新的i
i, j, a[j] = 2, 0, i; print(i, j, a)
x = y = z = 0; x, y, z = y + 1, x + 2, z + 3; [x, y] = y, x; print(x, y, z)
