# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
def copy(x):
    if hasattr(x, "__copy__"):
        return x.__copy__()
    t = type(x)
    if t is list or t is dict or t is set:
        return x.copy()
    if not hasattr(x, "__dict__") or isinstance(x, type) or callable(x) and hasattr(x, "__name__"):
        return x
    return _clone(x, lambda v: v)

def deepcopy(x, memo=None):
    memo = {} if memo is None else memo
    if id(x) in memo:
        return memo[id(x)][0]
    if hasattr(x, "__deepcopy__"):
        y = x.__deepcopy__(memo)
        memo[id(x)] = y, x
        return y
    t = type(x)
    if t is list:
        y = []
        memo[id(x)] = y, x
        for v in x:
            y.append(deepcopy(v, memo))
    elif t is dict:
        y = {}
        memo[id(x)] = y, x
        for k, v in x.items():
            y[deepcopy(k, memo)] = deepcopy(v, memo)
    elif t is tuple:
        y = tuple([deepcopy(v, memo) for v in x])
    elif t is set:
        y = {deepcopy(v, memo) for v in x}
    elif not hasattr(x, "__dict__") or isinstance(x, type) or callable(x) and hasattr(x, "__name__"):
        return x
    else:
        return _clone(x, lambda v: deepcopy(v, memo), memo)
    memo[id(x)] = y, x
    return y

def _clone(x, f, memo=None):
    cls = type(x)
    if isinstance(x, (list, set)):
        y = cls.__new__(cls)
        (y.extend if isinstance(x, list) else y.update)([f(v) for v in x])
    elif isinstance(x, dict):
        y = cls.__new__(cls)
        for k, v in x.items():
            dict.__setitem__(y, f(k), f(v))
    elif isinstance(x, tuple):
        y = tuple.__new__(cls, [f(v) for v in x])
    else:
        y = cls.__new__(cls)
    if memo is not None:
        memo[id(x)] = y, x
    for k, v in x.__dict__.items():
        y.__dict__[k] = f(v)
    return y
