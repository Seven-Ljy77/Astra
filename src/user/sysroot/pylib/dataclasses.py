# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
_missing = object()

class _Field:
    def __init__(self, default, factory, init=True, repr=True, compare=True):
        self.default, self.default_factory, self.init, self.repr, self.compare = default, factory, init, repr, compare

def field(*, default=_missing, default_factory=_missing, init=True, repr=True, compare=True):
    return _Field(default, default_factory, init, repr, compare)

class FrozenInstanceError(AttributeError):
    pass

def dataclass(cls=None, *, init=True, repr=True, eq=True, order=False, frozen=False):
    def decorate(cls):
        table = {}
        for base in reversed(cls.__mro__[1:]):
            table.update(getattr(base, "__dataclass_fields__", {}))
        for name in cls.__dict__.get("__annotations__", {}):
            value = cls.__dict__.get(name, _missing)
            f = value if isinstance(value, _Field) else _Field(value, _missing)
            f.name = name
            if isinstance(value, _Field):
                if f.default is _missing:
                    delattr(cls, name)
                else:
                    setattr(cls, name, f.default)
            table[name] = f
        cls.__dataclass_fields__ = table
        names = list(table)
        params = [n for n in names if table[n].init]

        def __init__(self, *args, **kw):
            if len(args) > len(params):
                raise TypeError("%s.__init__() takes %d positional arguments but %d were given" % (cls.__name__, len(params) + 1, len(args) + 1))
            given = dict(zip(params, args))
            for k in kw:
                if k not in params:
                    raise TypeError("%s.__init__() got an unexpected keyword argument %r" % (cls.__name__, k))
                if k in given:
                    raise TypeError("%s.__init__() got multiple values for argument %r" % (cls.__name__, k))
                given[k] = kw[k]
            for n in names:
                f = table[n]
                if n in given:
                    v = given[n]
                elif f.default_factory is not _missing:
                    v = f.default_factory()
                elif f.default is not _missing:
                    v = f.default
                else:
                    raise TypeError("%s.__init__() missing 1 required positional argument: %r" % (cls.__name__, n))
                object.__setattr__(self, n, v)
            if hasattr(self, "__post_init__"):
                self.__post_init__()
        def __repr__(self):
            return type(self).__qualname__ + "(" + ", ".join("%s=%r" % (n, getattr(self, n)) for n in names if table[n].repr) + ")"
        def key(self):
            return tuple([getattr(self, n) for n in names if table[n].compare])
        def compare(op):
            return lambda self, other: op(key(self), key(other)) if other.__class__ is self.__class__ else NotImplemented
        def frozen_set(self, name, value=None):
            raise FrozenInstanceError("cannot assign to field %r" % name)
        new = {}
        if init:
            new["__init__"] = __init__
        if repr:
            new["__repr__"] = __repr__
        if eq:
            new["__eq__"] = compare(lambda a, b: a == b)
            cls.__hash__ = (lambda self: hash(key(self))) if frozen else None
        if order:
            new["__lt__"], new["__le__"] = compare(lambda a, b: a < b), compare(lambda a, b: a <= b)
            new["__gt__"], new["__ge__"] = compare(lambda a, b: a > b), compare(lambda a, b: a >= b)
        if frozen:
            new["__setattr__"] = new["__delattr__"] = frozen_set
        for n, f in new.items():
            if n not in cls.__dict__:
                setattr(cls, n, f)
        return cls
    return decorate if cls is None else decorate(cls)

def fields(obj):
    return tuple(obj.__dataclass_fields__.values())

def asdict(obj):
    def conv(v):
        if hasattr(v, "__dataclass_fields__") and not isinstance(v, type):
            return {n: conv(getattr(v, n)) for n in v.__dataclass_fields__}
        if type(v) in (list, tuple):
            return type(v)([conv(x) for x in v])
        if type(v) is dict:
            return {conv(k): conv(x) for k, x in v.items()}
        return v
    return conv(obj)

def astuple(obj):
    return tuple([getattr(obj, n) for n in obj.__dataclass_fields__])

def replace(obj, **changes):
    return type(obj)(**{**{n: getattr(obj, n) for n in obj.__dataclass_fields__}, **changes})
