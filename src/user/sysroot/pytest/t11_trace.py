# 未捕获的异常: 调用栈、异常链、重复行的折叠
import sys
class MyError(Exception):
    pass
def a(n):
    return b(n)
def b(n):
    if n == 0:
        raise MyError("deep", n)
    return a(n - 1)
def c():
    try:
        a(2)
    except MyError:
        {}["missing"]
def forever(n):
    return forever(n + 1)
print("to stdout", flush=True)
print("to stderr", file=sys.stderr)
try:
    forever(0)
except RecursionError:
    print("recursion", flush=True)
try:
    c()
except KeyError as e:
    raise ValueError("final") from e
