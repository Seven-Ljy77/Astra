# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
_missing = object()

def reduce(function, iterable, initial=_missing):
    it = iter(iterable)
    if initial is _missing:
        try:
            value = next(it)
        except StopIteration:
            raise TypeError("reduce() of empty iterable with no initial value") from None
    else:
        value = initial
    for x in it:
        value = function(value, x)
    return value

def update_wrapper(wrapper, wrapped):
    for name in ("__name__", "__qualname__", "__doc__"):
        if hasattr(wrapped, name):
            setattr(wrapper, name, getattr(wrapped, name))
    wrapper.__wrapped__ = wrapped
    return wrapper

def wraps(wrapped):
    return lambda wrapper: update_wrapper(wrapper, wrapped)

class partial:
    def __init__(self, func, *args, **keywords):
        self.func, self.args, self.keywords = func, args, keywords
    def __call__(self, *args, **keywords):
        return self.func(*self.args, *args, **{**self.keywords, **keywords})

class _CacheInfo(tuple):
    def __repr__(self):
        return "CacheInfo(hits=%r, misses=%r, maxsize=%r, currsize=%r)" % tuple(self)
    hits = property(lambda self: self[0])
    misses = property(lambda self: self[1])
    maxsize = property(lambda self: self[2])
    currsize = property(lambda self: self[3])

def lru_cache(maxsize=128, typed=False):
    def decorate(func):
        data = {}            # 字典保持插入顺序: 最前面的是最久没有用过的
        hits = misses = 0
        def wrapper(*args, **kw):
            nonlocal hits, misses
            key = (args, tuple(sorted(kw.items()))) if kw else args
            value = data.get(key, _missing)
            if value is not _missing:
                hits += 1
                if maxsize is not None:
                    del data[key]
                    data[key] = value
                return value
            misses += 1
            value = func(*args, **kw)
            if maxsize != 0:
                data[key] = value
                if maxsize is not None and len(data) > maxsize:
                    del data[next(iter(data))]
            return value
        def cache_clear():
            nonlocal hits, misses
            data.clear()
            hits = misses = 0
        wrapper.cache_info = lambda: _CacheInfo((hits, misses, maxsize, len(data)))
        wrapper.cache_clear = cache_clear
        return update_wrapper(wrapper, func)
    if callable(maxsize):    # 不带括号的 @lru_cache
        func, maxsize = maxsize, 128
        return decorate(func)
    return decorate

def cache(func):
    return lru_cache(maxsize=None)(func)

class cached_property:
    def __init__(self, func):
        self.func = func
    def __set_name__(self, owner, name):
        self.name = name
    def __get__(self, obj, cls=None):
        if obj is None:
            return self
        value = obj.__dict__[self.name] = self.func(obj)
        return value

def cmp_to_key(cmp):
    class K:
        def __init__(self, obj):
            self.obj = obj
        def __lt__(self, other):
            return cmp(self.obj, other.obj) < 0
        def __gt__(self, other):
            return cmp(self.obj, other.obj) > 0
        def __eq__(self, other):
            return cmp(self.obj, other.obj) == 0
    return K

def total_ordering(cls):
    if "__lt__" in cls.__dict__:
        cls.__gt__ = lambda a, b: not (a < b or a == b)
        cls.__le__ = lambda a, b: a < b or a == b
        cls.__ge__ = lambda a, b: not a < b
    elif "__gt__" in cls.__dict__:
        cls.__lt__ = lambda a, b: not (a > b or a == b)
        cls.__ge__ = lambda a, b: a > b or a == b
        cls.__le__ = lambda a, b: not a > b
    elif "__le__" in cls.__dict__:
        cls.__gt__ = lambda a, b: not a <= b
        cls.__lt__ = lambda a, b: a <= b and not a == b
        cls.__ge__ = lambda a, b: not a <= b or a == b
    elif "__ge__" in cls.__dict__:
        cls.__lt__ = lambda a, b: not a >= b
        cls.__gt__ = lambda a, b: a >= b and not a == b
        cls.__le__ = lambda a, b: not a >= b or a == b
    else:
        raise ValueError("must define at least one ordering operation: < > <= >=")
    return cls
