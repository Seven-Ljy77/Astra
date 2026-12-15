# 异常: 各种控制流与finally的组合
def flow(k):
    log = []
    for i in range(3):
        try:
            log.append(("try", i))
            if k == 0 and i == 1: continue
            if k == 1 and i == 1: break
            if k == 2 and i == 1: return log + ["ret"]
            if k == 3 and i == 1: raise ValueError("v")
            if k == 4 and i == 1: [][1]
        except ValueError as e:
            log.append(("except", str(e)))
        except (IndexError, KeyError):
            log.append("index"); continue
        else:
            log.append("else")
        finally:
            log.append("fin")
    else:
        log.append("for-else")
    return log
for k in range(6): print(k, flow(k))
def ret():
    try: return "try"
    finally: print("cleanup")
print(ret())
def override():
    try: raise ValueError
    finally: return "finally wins"
print(override())
def nested():
    try:
        try: 1 / 0
        finally: print("inner finally")
    except ZeroDivisionError as e: print("outer", e)
    try:
        try: raise KeyError("a")
        except KeyError: raise ValueError("b")
    except ValueError as e: print(repr(e), repr(e.__context__), e.__cause__)
    try:
        try: raise KeyError("a")
        except KeyError as e: raise ValueError("b") from e
    except ValueError as e: print(repr(e.__cause__))
nested()
class MyErr(Exception):
    def __init__(self, code, msg): super().__init__(msg); self.code = code
class Sub(MyErr): pass
try: raise Sub(7, "bad thing")
except MyErr as e: print(type(e).__name__, e, e.code, e.args, isinstance(e, Exception))
def rer():
    try: raise TypeError("t")
    except TypeError:
        try: raise KeyError("k")
        except KeyError: pass
        raise
try: rer()
except TypeError as e: print("reraised", e)
try: raise RuntimeError
except RuntimeError as e: print(repr(e), str(e) == "", e.args)
try: assert 1 == 2, "math works"
except AssertionError as e: print("assert", e)
try: raise ValueError("a", 1)
except Exception as e: print(e, repr(e))
try:
    e = 1
    raise KeyError("gone")
except KeyError as e: pass
try: e
except NameError as x: print(x)
def gen():
    try: yield 1; yield 2
    except GeneratorExit: print("exit"); raise
    finally: print("fin")
g = gen(); next(g); g.close()
def loop():
    n = 0
    while True:
        try:
            n += 1
            if n < 3: continue
            if n == 5: break
        finally:
            try: int("x")
            except ValueError: pass
    return n
print(loop())
class CM:
    def __init__(self, n): self.n = n
    def __enter__(self): print("in", self.n); return self.n
    def __exit__(self, *a): print("out", self.n, a[0] and a[0].__name__)
def withret():
    for i in range(3):
        with CM(i) as a, CM(a + 10) as b:
            if i == 1: return a + b
print(withret())
for src in ("x = ", "if 1:\nprint(1)", "def f(:", "a b", "1 = x", "for", "return 1", "break", "x = 'abc", "f(a=1, 2)", "def f(a, a): pass", "x +* 1"):
    try: exec(src)
    except SyntaxError as e: print(type(e).__name__)
for v in (1, "s", ValueError):
    try: raise v
    except (TypeError, ValueError) as e: print(type(e).__name__, e)
try: raise StopIteration(5)
except StopIteration as e: print(e.value)
try: open("/no/such/file")
except FileNotFoundError as e: print(e, e.errno)
except OSError as e: print("oserror")
print([c.__name__ for c in ZeroDivisionError.__mro__])
