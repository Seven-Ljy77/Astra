# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
class deque:
    """双端队列: 用一个循环数组保存"""
    def __init__(self, iterable=(), maxlen=None):
        self.maxlen = maxlen
        self._a = [None] * 8
        self._h = self._n = 0
        self.extend(iterable)
    def _grow(self):
        n = len(self._a)
        self._a = [self._a[(self._h + i) % n] for i in range(self._n)] + [None] * max(self._n, 8)
        self._h = 0
    def append(self, x):
        if self.maxlen is not None and self._n == self.maxlen:
            if self.maxlen == 0:
                return
            self.popleft()
        if self._n == len(self._a):
            self._grow()
        self._a[(self._h + self._n) % len(self._a)] = x
        self._n += 1
    def appendleft(self, x):
        if self.maxlen is not None and self._n == self.maxlen:
            if self.maxlen == 0:
                return
            self.pop()
        if self._n == len(self._a):
            self._grow()
        self._h = (self._h - 1) % len(self._a)
        self._a[self._h] = x
        self._n += 1
    def pop(self):
        if not self._n:
            raise IndexError("pop from an empty deque")
        self._n -= 1
        i = (self._h + self._n) % len(self._a)
        x = self._a[i]
        self._a[i] = None
        return x
    def popleft(self):
        if not self._n:
            raise IndexError("pop from an empty deque")
        x = self._a[self._h]
        self._a[self._h] = None
        self._h = (self._h + 1) % len(self._a)
        self._n -= 1
        return x
    def extend(self, iterable):
        for x in iterable:
            self.append(x)
    def extendleft(self, iterable):
        for x in iterable:
            self.appendleft(x)
    def clear(self):
        self._a = [None] * 8
        self._h = self._n = 0
    def rotate(self, n=1):
        if self._n:
            a = list(self)
            n %= len(a)
            a = a[-n:] + a[:-n] if n else a
            self.clear()
            self.extend(a)
    def copy(self):
        return deque(self, self.maxlen)
    def count(self, x):
        return list(self).count(x)
    def index(self, x):
        return list(self).index(x)
    def remove(self, x):
        a = list(self)
        if x not in a:
            raise ValueError("deque.remove(x): x not in deque")
        a.remove(x)
        self.clear()
        self.extend(a)
    def reverse(self):
        a = list(self)[::-1]
        self.clear()
        self.extend(a)
    def _pos(self, i):
        if i < 0:
            i += self._n
        if not 0 <= i < self._n:
            raise IndexError("deque index out of range")
        return (self._h + i) % len(self._a)
    def __getitem__(self, i):
        return self._a[self._pos(i)]
    def __setitem__(self, i, x):
        self._a[self._pos(i)] = x
    def __len__(self):
        return self._n
    def __iter__(self):
        a, h, n = self._a, self._h, self._n
        for i in range(n):
            if self._n != n:
                raise RuntimeError("deque mutated during iteration")
            yield a[(h + i) % len(a)]
    def __reversed__(self):
        return iter(list(self)[::-1])
    def __contains__(self, x):
        return x in list(self)
    def __eq__(self, other):
        return isinstance(other, deque) and list(self) == list(other)
    def __iadd__(self, other):
        self.extend(other)
        return self
    def __repr__(self):
        tail = "" if self.maxlen is None else ", maxlen=%d" % self.maxlen
        return "deque(%r%s)" % (list(self), tail)

class defaultdict(dict):
    def __init__(self, default_factory=None, *args, **kw):
        super().__init__(*args, **kw)
        self.default_factory = default_factory
    def __missing__(self, key):
        if self.default_factory is None:
            raise KeyError(key)
        value = self[key] = self.default_factory()
        return value
    def copy(self):
        return defaultdict(self.default_factory, self)
    def __repr__(self):
        return "defaultdict(%r, %s)" % (self.default_factory, dict.__repr__(self))

class OrderedDict(dict):
    def move_to_end(self, key, last=True):
        value = self.pop(key)
        if last:
            self[key] = value
        else:
            rest = list(self.items())
            self.clear()
            self[key] = value
            self.update(rest)
    def popitem(self, last=True):
        if not self:
            raise KeyError("dictionary is empty")
        key = next(reversed(self)) if last else next(iter(self))
        return key, self.pop(key)
    def __repr__(self):
        return "OrderedDict(%s)" % (list(self.items()) if self else "")

class Counter(dict):
    def __init__(self, iterable=None, **kw):
        super().__init__()
        self.update(iterable, **kw)
    def __missing__(self, key):
        return 0
    def update(self, iterable=None, **kw):
        self._add(iterable, 1)
        self._add(kw, 1)
    def subtract(self, iterable=None, **kw):
        self._add(iterable, -1)
        self._add(kw, -1)
    def _add(self, iterable, sign):
        if iterable is None:
            return
        if isinstance(iterable, dict):
            for k, n in iterable.items():
                self[k] = self.get(k, 0) + sign * n
        else:
            for k in iterable:
                self[k] = self.get(k, 0) + sign
    def most_common(self, n=None):
        items = sorted(self.items(), key=lambda kv: kv[1], reverse=True)
        return items if n is None else items[:n]
    def elements(self):
        for k, n in self.items():
            for _ in range(n):
                yield k
    def total(self):
        return sum(self.values())
    def copy(self):
        return Counter(self)
    def _combine(self, other, op):
        r = Counter()
        for k in list(self) + [k for k in other if k not in self]:
            n = op(self[k], other[k])
            if n > 0:
                r[k] = n
        return r
    def __add__(self, other):
        return self._combine(other, lambda a, b: a + b)
    def __sub__(self, other):
        return self._combine(other, lambda a, b: a - b)
    def __and__(self, other):
        return self._combine(other, min)
    def __or__(self, other):
        return self._combine(other, max)
    def __repr__(self):
        if not self:
            return "Counter()"
        return "Counter({%s})" % ", ".join("%r: %r" % kv for kv in self.most_common())

def namedtuple(typename, field_names, *, defaults=()):
    if isinstance(field_names, str):
        field_names = field_names.replace(",", " ").split()
    fields = tuple(field_names)
    defaults = dict(zip(fields[len(fields) - len(defaults):], defaults))
    def __new__(cls, *args, **kw):
        if len(args) > len(fields):
            raise TypeError("%s.__new__() takes %d positional arguments but %d were given" % (typename, len(fields) + 1, len(args) + 1))
        values = list(args)
        for name in fields[len(args):]:
            if name in kw:
                values.append(kw.pop(name))
            elif name in defaults:
                values.append(defaults[name])
            else:
                raise TypeError("%s.__new__() missing required argument: %r" % (typename, name))
        if kw:
            raise TypeError("%s.__new__() got an unexpected keyword argument %r" % (typename, next(iter(kw))))
        return tuple.__new__(cls, values)
    def __repr__(self):
        return type(self).__name__ + "(" + ", ".join("%s=%r" % kv for kv in zip(fields, self)) + ")"
    def _asdict(self):
        return dict(zip(fields, self))
    def _replace(self, **kw):
        return type(self)(**{**self._asdict(), **kw})
    space = {"__new__": __new__, "__repr__": __repr__, "_asdict": _asdict, "_replace": _replace, "_fields": fields,
             "_make": classmethod(lambda cls, it: cls(*it))}
    for i, name in enumerate(fields):
        space[name] = property(lambda self, i=i: self[i])
    return type(typename, (tuple,), space)

class ChainMap:
    def __init__(self, *maps):
        self.maps = list(maps) or [{}]
    def __getitem__(self, key):
        for m in self.maps:
            if key in m:
                return m[key]
        raise KeyError(key)
    def get(self, key, default=None):
        return self[key] if key in self else default
    def __contains__(self, key):
        return any(key in m for m in self.maps)
    def __setitem__(self, key, value):
        self.maps[0][key] = value
    def __iter__(self):
        return iter(dict.fromkeys(k for m in reversed(self.maps) for k in m))
    def __len__(self):
        return len(set().union(*self.maps))
    def new_child(self, m=None):
        return ChainMap({} if m is None else m, *self.maps)
