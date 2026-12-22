# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
# 随机数发生器 (MT19937) 在C模块_random里; 种子与取值方式与CPython相同, 所以同一个整数种子得到同样的序列
import _random
import time
from math import ceil, cos, log, pi, sin, sqrt

class Random:
    def __init__(self, x=None):
        self._s = _random.new()
        self.seed(x)
    def seed(self, a=None):
        if a is None:
            a = time.time_ns()
        if not isinstance(a, int):
            raise TypeError("only integer seeds are supported")
        _random.seed(self._s, a)
        self._gauss = None
    def random(self):
        return _random.random(self._s)
    def getrandbits(self, k):
        return _random.getrandbits(self._s, k)
    def _below(self, n):
        k = n.bit_length()
        r = _random.getrandbits(self._s, k)
        while r >= n:
            r = _random.getrandbits(self._s, k)
        return r
    def randrange(self, start, stop=None, step=1):
        if stop is None:
            start, stop = 0, start
        n = (stop - start + step - (1 if step > 0 else -1)) // step    # 个数可能超过64位, 不能用len
        if n <= 0:
            raise ValueError("empty range for randrange()")
        return start + step * self._below(n)
    def randint(self, a, b):
        return self.randrange(a, b + 1)
    def choice(self, seq):
        if not seq:
            raise IndexError("Cannot choose from an empty sequence")
        return seq[self._below(len(seq))]
    def choices(self, population, weights=None, *, cum_weights=None, k=1):
        n = len(population)
        if cum_weights is None:
            if weights is None:
                return [population[int(self.random() * n)] for _ in range(k)]
            cum_weights, t = [], 0
            for w in weights:
                t += w
                cum_weights.append(t)
        from bisect import bisect
        total = cum_weights[-1] + 0.0
        return [population[bisect(cum_weights, self.random() * total, 0, n - 1)] for _ in range(k)]
    def shuffle(self, x):
        for i in reversed(range(1, len(x))):
            j = self._below(i + 1)
            x[i], x[j] = x[j], x[i]
    def sample(self, population, k):
        n = len(population)
        if not 0 <= k <= n:
            raise ValueError("Sample larger than population or is negative")
        result = [None] * k
        setsize = 21
        if k > 5:
            setsize += 4 ** ceil(log(k * 3, 4))
        if n <= setsize:
            pool = list(population)
            for i in range(k):
                j = self._below(n - i)
                result[i] = pool[j]
                pool[j] = pool[n - i - 1]
        else:
            selected = set()
            for i in range(k):
                j = self._below(n)
                while j in selected:
                    j = self._below(n)
                selected.add(j)
                result[i] = population[j]
        return result
    def uniform(self, a, b):
        return a + (b - a) * self.random()
    def expovariate(self, lambd):
        return -log(1.0 - self.random()) / lambd
    def gauss(self, mu, sigma):
        z, self._gauss = self._gauss, None
        if z is None:
            x = self.random() * 2.0 * pi
            g = sqrt(-2.0 * log(1.0 - self.random()))
            z = cos(x) * g
            self._gauss = sin(x) * g
        return mu + z * sigma

_inst = Random()
seed, random, getrandbits = _inst.seed, _inst.random, _inst.getrandbits
randrange, randint, choice, choices = _inst.randrange, _inst.randint, _inst.choice, _inst.choices
shuffle, sample, uniform, gauss, expovariate = _inst.shuffle, _inst.sample, _inst.uniform, _inst.gauss, _inst.expovariate
