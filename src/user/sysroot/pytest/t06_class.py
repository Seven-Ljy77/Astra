# 类: 继承、super、特殊方法、属性、运算符重载
class Animal:
    count = 0
    def __init__(self, name):
        self.name = name; Animal.count += 1
    def speak(self): return "..."
    def __str__(self): return f"{type(self).__name__}({self.name}): {self.speak()}"
class Dog(Animal):
    def speak(self): return "woof"
class Puppy(Dog):
    def __init__(self, name, age):
        super().__init__(name); self.age = age
    def speak(self): return super().speak() + "!"
for a in (Animal("x"), Dog("rex"), Puppy("bit", 1)): print(a)
print(Animal.count, isinstance(a, Dog), issubclass(Puppy, Animal), issubclass(Dog, Puppy), Puppy.__mro__[1].__name__, a.__class__.__name__, a.__dict__)
class A:
    def f(self): return "A"
class B(A):
    def f(self): return "B" + super().f()
class C(A):
    def f(self): return "C" + super().f()
class D(B, C):
    def f(self): return "D" + super().f()
print(D().f(), [k.__name__ for k in D.__mro__])
try:
    class Bad(A, B): pass
except TypeError as e: print("TypeError: no MRO")
class Vec:
    def __init__(self, x, y): self.x, self.y = x, y
    def __repr__(self): return f"Vec({self.x}, {self.y})"
    def __add__(self, o): return Vec(self.x + o.x, self.y + o.y) if isinstance(o, Vec) else NotImplemented
    def __mul__(self, k): return Vec(self.x * k, self.y * k)
    __rmul__ = __mul__
    def __neg__(self): return Vec(-self.x, -self.y)
    def __eq__(self, o): return isinstance(o, Vec) and (self.x, self.y) == (o.x, o.y)
    def __hash__(self): return hash((self.x, self.y))
    def __abs__(self): return (self.x ** 2 + self.y ** 2) ** 0.5
    def __bool__(self): return bool(self.x or self.y)
    def __iadd__(self, o): self.x += o.x; self.y += o.y; return self
    def __getitem__(self, i): return (self.x, self.y)[i]
    def __len__(self): return 2
    def __lt__(self, o): return abs(self) < abs(o)
    def __call__(self, k): return self.x + k
v = Vec(1, 2); w = Vec(3, 4)
print(v + w, v * 3, 3 * v, -v, v == Vec(1, 2), v != w, abs(w), bool(Vec(0, 0)), {v: 1}[Vec(1, 2)], list(w), w[1], len(w), v(10), sorted([w, v]), max(v, w), v > w)
v += w; print(v, [v], str(v))
try: v + 5
except TypeError as e: print(e)
class Temp:
    unit = "C"
    def __init__(self): self._t = 0
    @property
    def t(self): return self._t
    @t.setter
    def t(self, v):
        if v < -273: raise ValueError("too cold")
        self._t = v
    @classmethod
    def make(cls, v): o = cls(); o.t = v; return o
    @staticmethod
    def conv(c): return c * 9 / 5 + 32
t = Temp.make(25); t.t += 5; print(t.t, Temp.conv(100), t.conv(0), t.unit)
try: t.t = -300
except ValueError as e: print(e)
class Stack(list):
    def push(self, x): self.append(x)
    def peek(self): return self[-1]
    def __repr__(self): return "Stack" + super().__repr__()
s = Stack([1, 2]); s.push(3); print(s, s.peek(), len(s), isinstance(s, list), s == [1, 2, 3], s[0], sum(s))
class Default(dict):
    def __missing__(self, k): self[k] = v = k * 2; return v
    def __setitem__(self, k, v): super().__setitem__(k, v + 1 if isinstance(v, int) else v)
d = Default(a=1); print(d["ab"], d["a"], d); d["n"] = 5; print(d)
class Dyn:
    def __getattr__(self, n): return "dyn_" + n
    def __setattr__(self, n, v): object.__setattr__(self, n, v * 2)
    def __contains__(self, x): return x == 42
    def __enter__(self): print("enter"); return self
    def __exit__(self, t, v, tb): print("exit", t.__name__ if t else None, v); return t is KeyError
y = Dyn(); y.z = 4; print(y.z, y.foo, 42 in y, 1 in y, hasattr(y, "q"), getattr(y, "k"))
with y as q: print("body", q is y)
with y: raise KeyError("swallowed")
try:
    with y, Dyn() as r: raise ValueError("out")
except ValueError as e: print("got", e)
class Range3:
    def __init__(self): self.i = 0
    def __iter__(self): return self
    def __next__(self):
        self.i += 1
        if self.i > 3: raise StopIteration
        return self.i
print(list(Range3()), [a * 2 for a in Range3()], 2 in Range3(), dict.fromkeys(Range3()))
class Priv:
    __x = 1
    def __init__(self): self.__y = 2
    def get(self): return self.__x + self.__y
p = Priv(); print(p.get(), sorted(p.__dict__), hasattr(p, "__y"))
class Meta2:
    registry = []
    def __init_subclass__(cls, **kw): super().__init_subclass__(); Meta2.registry.append(cls.__name__)
class M1(Meta2): pass
class M2(Meta2): pass
print(Meta2.registry)
class Desc:
    def __set_name__(self, owner, name): self.n = name
    def __get__(self, obj, cls): return self if obj is None else obj.__dict__.get(self.n, "unset")
    def __set__(self, obj, v): obj.__dict__[self.n] = v + 1
class HasD: f = Desc()
h = HasD(); print(h.f); h.f = 1; print(h.f, h.__dict__)
class Money(int):
    def __str__(self): return "$" + super().__str__()
m = Money(5); print(m, m + 1, str(m), int(m), m * 2 == 10, [m], Money(7) > m)
class Once:
    inst = None
    def __new__(cls, *a):
        if cls.inst is None: cls.inst = super().__new__(cls)
        return cls.inst
print(Once() is Once(1))
X = type("X", (A,), {"val": 3, "g": lambda self: self.val}); print(X().g(), X().f(), X.__name__)
del v.x; print(hasattr(v, "x"), getattr(v, "x", None)); setattr(v, "x", 1); print(v.x, callable(v), callable(3))
for f in (lambda: Animal(), lambda: Dog("a").zzz, lambda: Dog.zzz, lambda: A(1), lambda: len(Dog("a")), lambda: Dog("a") < Dog("b"), lambda: Dog("a")[0], lambda: object().x):
    try: print(f())
    except Exception as e: print(type(e).__name__, e)
print(A.__name__, type(5), type("a"), A, D.__qualname__, type(A), type(None), int, [int, str])
