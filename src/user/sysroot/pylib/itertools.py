# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
def count(start=0, step=1):
    while True:
        yield start
        start += step

def cycle(iterable):
    saved = []
    for x in iterable:
        yield x
        saved.append(x)
    while saved:
        yield from saved

def repeat(obj, times=None):
    if times is None:
        while True:
            yield obj
    for _ in range(times):
        yield obj

def accumulate(iterable, func=None, *, initial=None):
    it = iter(iterable)
    total = initial
    if initial is None:
        try:
            total = next(it)
        except StopIteration:
            return
    yield total
    for x in it:
        total = total + x if func is None else func(total, x)
        yield total

class chain:
    def __init__(self, *iterables):
        self._it = self._run(iterables)
    @classmethod
    def from_iterable(cls, iterables):
        c = cls()
        c._it = cls._run(iterables)
        return c
    @staticmethod
    def _run(iterables):
        for it in iterables:
            yield from it
    def __iter__(self):
        return self._it
    def __next__(self):
        return next(self._it)

def compress(data, selectors):
    return (d for d, s in zip(data, selectors) if s)

def dropwhile(pred, iterable):
    it = iter(iterable)
    for x in it:
        if not pred(x):
            yield x
            break
    yield from it

def takewhile(pred, iterable):
    for x in iterable:
        if not pred(x):
            return
        yield x

def filterfalse(pred, iterable):
    for x in iterable:
        if not (x if pred is None else pred(x)):
            yield x

def starmap(func, iterable):
    for args in iterable:
        yield func(*args)

def islice(iterable, *args):
    s = slice(*args)
    start, stop, step = s.start or 0, s.stop, s.step or 1
    if stop is not None and stop <= start:
        return
    i, want = 0, start
    for x in iterable:
        if i == want:
            yield x
            want += step
        i += 1
        if stop is not None and (i >= stop or want >= stop):
            return

def pairwise(iterable):
    it = iter(iterable)
    for a in it:
        for b in it:
            yield a, b
            a = b

def tee(iterable, n=2):
    it = iter(iterable)
    queues = [[] for _ in range(n)]
    def gen(q):
        while True:
            if not q:
                try:
                    x = next(it)
                except StopIteration:
                    return
                for other in queues:
                    other.append(x)
            yield q.pop(0)
    return tuple(gen(q) for q in queues)

def zip_longest(*iterables, fillvalue=None):
    its = [iter(i) for i in iterables]
    active = len(its)
    while active:
        row = []
        for i, it in enumerate(its):
            x = fillvalue
            if it is not None:
                try:
                    x = next(it)
                except StopIteration:
                    its[i] = None
                    active -= 1
                    if not active:
                        return
            row.append(x)
        yield tuple(row)

def groupby(iterable, key=None):
    group, last, first = [], None, True
    for x in iterable:
        k = x if key is None else key(x)
        if not first and k != last:
            yield last, iter(group)
            group = []
        group.append(x)
        last, first = k, False
    if not first:
        yield last, iter(group)

def product(*iterables, repeat=1):
    pools = [tuple(p) for p in iterables] * repeat
    idx = [0] * len(pools)
    if not all(pools):
        return
    while True:
        yield tuple([p[i] for p, i in zip(pools, idx)])
        k = len(pools) - 1
        while k >= 0:
            idx[k] += 1
            if idx[k] < len(pools[k]):
                break
            idx[k] = 0
            k -= 1
        if k < 0:
            return

def permutations(iterable, r=None):
    pool = tuple(iterable)
    n = len(pool)
    r = n if r is None else r
    if r > n:
        return
    idx = list(range(n))
    cyc = list(range(n, n - r, -1))
    yield tuple([pool[i] for i in idx[:r]])
    while n:
        for i in reversed(range(r)):
            cyc[i] -= 1
            if cyc[i] == 0:
                idx[i:] = idx[i + 1:] + idx[i:i + 1]
                cyc[i] = n - i
            else:
                j = cyc[i]
                idx[i], idx[-j] = idx[-j], idx[i]
                yield tuple([pool[i] for i in idx[:r]])
                break
        else:
            return

def combinations(iterable, r):
    pool = tuple(iterable)
    n = len(pool)
    if r > n:
        return
    idx = list(range(r))
    while True:
        yield tuple([pool[i] for i in idx])
        for i in reversed(range(r)):
            if idx[i] != i + n - r:
                break
        else:
            return
        idx[i] += 1
        for j in range(i + 1, r):
            idx[j] = idx[j - 1] + 1

def combinations_with_replacement(iterable, r):
    pool = tuple(iterable)
    n = len(pool)
    if not n and r:
        return
    idx = [0] * r
    while True:
        yield tuple([pool[i] for i in idx])
        for i in reversed(range(r)):
            if idx[i] != n - 1:
                break
        else:
            return
        idx[i:] = [idx[i] + 1] * (r - i)
