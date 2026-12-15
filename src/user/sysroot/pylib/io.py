# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
class StringIO:
    def __init__(self, text=""):
        self._s = text
        self._pos = 0
    def write(self, s):
        self._s = self._s[:self._pos] + s + self._s[self._pos + len(s):]
        self._pos += len(s)
        return len(s)
    def read(self, n=-1):
        end = len(self._s) if n is None or n < 0 else self._pos + n
        r = self._s[self._pos:end]
        self._pos += len(r)
        return r
    def readline(self):
        i = self._s.find("\n", self._pos)
        return self.read(-1 if i < 0 else i + 1 - self._pos)
    def __iter__(self):
        return iter(self.readline, "")
    def getvalue(self):
        return self._s
    def seek(self, pos):
        self._pos = pos
    def flush(self):
        pass
    def close(self):
        pass
