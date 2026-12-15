# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
# 类型标注在运行时没有作用, 这里只让名字存在
class _Any:
    def __getitem__(self, item):
        return self
    def __or__(self, other):
        return self
    __ror__ = __or__
    def __call__(self, *args, **kw):
        return self

Any = Union = Optional = List = Dict = Tuple = Set = Callable = Iterable = Iterator = Generator = Sequence = _Any()
FrozenSet = Type = Mapping = Literal = ClassVar = Final = Hashable = Self = NoReturn = _Any()
TYPE_CHECKING = False

def TypeVar(name, *args, **kw):
    return _Any()

class Generic:
    def __class_getitem__(cls, item):
        return cls

Protocol = Generic

def cast(typ, value):
    return value

def NamedTuple(name, fields):
    from collections import namedtuple
    return namedtuple(name, [f for f, t in fields])
