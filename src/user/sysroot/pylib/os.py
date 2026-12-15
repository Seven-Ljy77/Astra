# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
from _os import listdir, remove, unlink, _exists, _isdir, _isfile

name = "posix"
sep = "/"
linesep = "\n"
environ = {}

def getenv(key, default=None):
    return environ.get(key, default)

class path:
    sep = "/"
    exists, isdir, isfile = staticmethod(_exists), staticmethod(_isdir), staticmethod(_isfile)
    @staticmethod
    def join(a, *rest):
        for b in rest:
            a = b if b.startswith("/") else a + b if not a or a.endswith("/") else a + "/" + b
        return a
    @staticmethod
    def split(p):
        i = p.rfind("/") + 1
        head, tail = p[:i], p[i:]
        return (head.rstrip("/") or head), tail
    @staticmethod
    def basename(p):
        return path.split(p)[1]
    @staticmethod
    def dirname(p):
        return path.split(p)[0]
    @staticmethod
    def splitext(p):
        i = p.rfind(".")
        j = p.rfind("/") + 1
        return (p[:i], p[i:]) if i > j and p[j:i].strip(".") else (p, "")
