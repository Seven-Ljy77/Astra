# 标准库: 内置模块与用Python写的模块
import itertools as it, functools, collections, heapq, bisect, json, string, operator, copy, contextlib, random
from collections import deque, Counter, defaultdict, namedtuple, OrderedDict, ChainMap
from dataclasses import dataclass, field, asdict, replace
import os.path
print(list(it.islice(it.count(5, 2), 4)), list(it.chain("ab", [1])), list(it.accumulate([1, 2, 3, 4])), list(it.product("ab", [1, 2])), list(it.permutations([1, 2, 3], 2)))
print(list(it.combinations("abcd", 2)), [(k, list(g)) for k, g in it.groupby("aabbbc")], list(it.zip_longest("abc", "x", fillvalue="-")), list(it.takewhile(lambda x: x < 3, range(9))), list(it.dropwhile(lambda x: x < 3, range(5))))
print(list(it.islice("abcdefg", 1, 6, 2)), list(it.pairwise("abcd")), list(it.starmap(pow, [(2, 3), (3, 2)])), len(list(it.permutations(range(6)))), list(it.chain.from_iterable(["ab", "c"])), list(it.combinations_with_replacement("ab", 2)), [list(x) for x in it.tee([1, 2])])
print(functools.reduce(lambda a, b: a * b, range(1, 6)), functools.partial(int, base=2)("101"), sorted([3, 1, 2], key=functools.cmp_to_key(lambda a, b: b - a)))
@functools.lru_cache(maxsize=None)
def fib(n): return n if n < 2 else fib(n - 1) + fib(n - 2)
print(fib(100), fib.cache_info(), fib.__name__)
d = deque([1, 2, 3], maxlen=4); d.append(4); d.append(5); d.appendleft(0); print(d, d[0], d[-1], len(d), d.pop(), d.popleft(), list(d)); d.rotate(1); print(d, 3 in d)
q = deque()
for i in range(1000): q.append(i); q.append(-i); q.popleft()
print(len(q), q[0], sum(q))
c = Counter("mississippi"); print(c, c.most_common(2), c["z"], c + Counter("miss"), sorted(c.elements())[:4], c.total() if hasattr(c, "total") else 11)
dd = defaultdict(list); dd["a"].append(1); dd["b"].append(2); print(dd, dict(dd))
P = namedtuple("P", "x y"); p = P(1, y=2); print(p, p.x, p[1], p._replace(x=5), p._asdict(), p == (1, 2), P._make([7, 8])); a, b = p; print(a + b)
od = OrderedDict(a=1, b=2); od.move_to_end("a"); print(list(od), od.popitem(last=False))
print(ChainMap({"a": 1}, {"a": 2, "b": 3})["b"])
h = [5, 2, 8, 1, 9, 3]; heapq.heapify(h); heapq.heappush(h, 0); print([heapq.heappop(h) for _ in range(len(h))], heapq.nlargest(2, [4, 9, 1]), heapq.nsmallest(2, [4, 9, 1]))
l = [1, 3, 3, 5]; print(bisect.bisect_left(l, 3), bisect.bisect(l, 3)); bisect.insort(l, 4); print(l)
obj = {"name": "测试", "n": [1, 2.5, -3e10, True, None], "s": "a\"b\n", "e": {}, "l": [], "t": (1, 2)}
t = json.dumps(obj); print(t); print(json.loads(t) == {**obj, "t": [1, 2]}); print(json.dumps(obj, indent=2, sort_keys=True, ensure_ascii=False)); print(json.loads(' {"a" : [1, {"b": "\\u4e2d\\n"}], "c": -1.5e3} '))
for bad in ("", "[1,", "{1: 2}", "[1 2]", "nul", '"abc', "1 2"):
    try: json.loads(bad)
    except json.JSONDecodeError as e: print(e)
try: json.dumps({1, 2})
except TypeError as e: print(e)
@dataclass(order=True)
class Item:
    name: str
    price: float = 1.5
    tags: list = field(default_factory=list)
    def total(self, n): return self.price * n
i = Item("pen"); i.tags.append("x"); print(i, i.total(4), Item("a", 2) == Item("a", 2), Item("a") < Item("b"), asdict(i), replace(i, price=3), Item("z").tags)
try: Item()
except TypeError as e: print("TypeError")
@contextlib.contextmanager
def ctx(n):
    print("open", n)
    try: yield n * 2
    finally: print("close", n)
with ctx(3) as v: print(v)
with contextlib.suppress(ZeroDivisionError): 1 / 0
x = [1, [2, 3], {"k": [4]}]; y = copy.copy(x); z = copy.deepcopy(x); x[1].append(9); print(y, z)
print(string.ascii_lowercase[:5], string.digits, operator.itemgetter(1)([5, 6]), operator.attrgetter("real")(5), os.path.join("/a", "b", "c.txt"), os.path.splitext("/x/y.tar.gz"), os.path.basename("/a/b"), os.path.dirname("/a/b"))
r = random.Random(42); print(r.random(), r.randint(1, 100), r.choice("abcdef"), r.uniform(1, 2), r.gauss(0, 1), r.getrandbits(70), r.sample(range(100), 5))
s = list(range(10)); r.shuffle(s); print(s, r.choices("ab", k=5), r.randrange(0, 100, 5)); random.seed(7); print(random.random(), random.randint(0, 10**30))
random.seed(2**100 + 5); print([random.random() for _ in range(3)])
with open("t09.tmp", "w") as f: print(f.write("line1\nline2\n中文\n"), f.name); f.writelines(["x\n", "y"])
with open("t09.tmp", "a") as f: print("appended", 42, file=f)
with open("t09.tmp") as f: print(f.readline(), [l.rstrip() for l in f])
with open("t09.tmp") as f: print(len(f.read()), repr(f.read()))
with open("t09.tmp") as f: print(f.read(3), f.readlines()[-1])
print(os.path.exists("t09.tmp"), os.path.isdir("."), "t09.tmp" in os.listdir(".")); os.remove("t09.tmp"); print(os.path.exists("t09.tmp"))
try: f.read()
except ValueError as e: print(e)
