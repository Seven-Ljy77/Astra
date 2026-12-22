# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。接口依据 CPython 3.10 的文档。
class JSONDecodeError(ValueError):
    def __init__(self, msg, doc, pos):
        line = doc.count("\n", 0, pos) + 1
        col = pos - doc.rfind("\n", 0, pos)
        super().__init__("%s: line %d column %d (char %d)" % (msg, line, col, pos))
        self.msg, self.doc, self.pos = msg, doc, pos

_escape = {'"': '\\"', "\\": "\\\\", "\n": "\\n", "\r": "\\r", "\t": "\\t", "\b": "\\b", "\f": "\\f"}

def _quote(s, ascii_only):
    out = []
    for c in s:
        n = ord(c)
        if c in _escape:
            out.append(_escape[c])
        elif n < 32 or (ascii_only and 126 < n < 0x10000):
            out.append("\\u%04x" % n)
        elif ascii_only and n >= 0x10000:
            n -= 0x10000
            out.append("\\u%04x\\u%04x" % (0xd800 + (n >> 10), 0xdc00 + (n & 1023)))
        else:
            out.append(c)
    return '"' + "".join(out) + '"'

def dumps(obj, *, indent=None, separators=None, sort_keys=False, ensure_ascii=True, default=None):
    if isinstance(indent, int):
        indent = " " * indent
    comma, colon = separators or ((", ", ": ") if indent is None else (",", ": "))
    out = []
    def key_of(k):
        if isinstance(k, str):
            return k
        if k is None or isinstance(k, (bool, int, float)):
            return {True: "true", False: "false"}[k] if isinstance(k, bool) else "null" if k is None else repr(k)
        raise TypeError("keys must be str, int, float, bool or None, not " + type(k).__name__)
    def items(open_, close, seq, depth, put):
        if not seq:
            out.append(open_ + close)
            return
        out.append(open_)
        nl = "" if indent is None else "\n" + indent * (depth + 1)
        for i, x in enumerate(seq):
            out.append((comma if i else "") + nl)
            put(x)
        out.append(("" if indent is None else "\n" + indent * depth) + close)
    def emit(v, depth):
        if v is None:
            out.append("null")
        elif v is True:
            out.append("true")
        elif v is False:
            out.append("false")
        elif isinstance(v, str):
            out.append(_quote(v, ensure_ascii))
        elif isinstance(v, int):
            out.append(int.__repr__(v))
        elif isinstance(v, float):
            out.append("NaN" if v != v else "Infinity" if v == float("inf") else "-Infinity" if v == -float("inf") else float.__repr__(v))
        elif isinstance(v, (list, tuple)):
            items("[", "]", v, depth, lambda x: emit(x, depth + 1))
        elif isinstance(v, dict):
            pairs = sorted(v.items()) if sort_keys else list(v.items())
            def put(kv):
                out.append(_quote(key_of(kv[0]), ensure_ascii) + colon)
                emit(kv[1], depth + 1)
            items("{", "}", pairs, depth, put)
        elif default is not None:
            emit(default(v), depth)
        else:
            raise TypeError("Object of type %s is not JSON serializable" % type(v).__name__)
    emit(obj, 0)
    return "".join(out)

def loads(s):
    n = len(s)
    if not s.isascii():      # 按位置存取非ASCII字符串需要从头数, 先拆成列表
        chars = list(s)
    else:
        chars = s
    def skip(i):
        while i < n and chars[i] in " \t\n\r":
            i += 1
        return i
    def string(i):
        begin, out = i - 1, []
        while True:
            if i >= n:
                raise JSONDecodeError("Unterminated string starting at", s, begin)
            c = chars[i]
            i += 1
            if c == '"':
                return "".join(out), i
            if c != "\\":
                if c < " ":
                    raise JSONDecodeError("Invalid control character at", s, i - 1)
                out.append(c)
                continue
            c = chars[i] if i < n else ""
            i += 1
            if c == "u":
                code = int("".join(chars[i:i + 4]), 16)
                i += 4
                if 0xd800 <= code < 0xdc00 and "".join(chars[i:i + 2]) == "\\u":
                    low = int("".join(chars[i + 2:i + 6]), 16)
                    code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00)
                    i += 6
                out.append(chr(code))
            elif c and c in '"\\/bfnrt':
                out.append({"b": "\b", "f": "\f", "n": "\n", "r": "\r", "t": "\t"}.get(c, c))
            else:
                raise JSONDecodeError("Invalid \\escape", s, i - 2)
    def value(i):
        i = skip(i)
        c = chars[i] if i < n else ""
        if c == '"':
            return string(i + 1)
        if c == "{":
            d = {}
            i = skip(i + 1)
            if i < n and chars[i] == "}":
                return d, i + 1
            while True:
                i = skip(i)
                if i >= n or chars[i] != '"':
                    raise JSONDecodeError("Expecting property name enclosed in double quotes", s, i)
                k, i = string(i + 1)
                i = skip(i)
                if i >= n or chars[i] != ":":
                    raise JSONDecodeError("Expecting ':' delimiter", s, i)
                d[k], i = value(i + 1)
                i = skip(i)
                if i < n and chars[i] == "}":
                    return d, i + 1
                if i >= n or chars[i] != ",":
                    raise JSONDecodeError("Expecting ',' delimiter", s, i)
                i += 1
        if c == "[":
            a = []
            i = skip(i + 1)
            if i < n and chars[i] == "]":
                return a, i + 1
            while True:
                v, i = value(i)
                a.append(v)
                i = skip(i)
                if i < n and chars[i] == "]":
                    return a, i + 1
                if i >= n or chars[i] != ",":
                    raise JSONDecodeError("Expecting ',' delimiter", s, i)
                i += 1
        for word, v in (("null", None), ("true", True), ("false", False), ("NaN", float("nan")), ("Infinity", float("inf")), ("-Infinity", -float("inf"))):
            if c == word[0] and "".join(chars[i:i + len(word)]) == word:
                return v, i + len(word)
        j = i
        while j < n and chars[j] in "+-0123456789.eE":
            j += 1
        text = "".join(chars[i:j])
        if not text or not (text[0].isdigit() or text[0] == "-" and text[1:2].isdigit()):
            raise JSONDecodeError("Expecting value", s, i)
        return (int(text) if text.lstrip("-").isdigit() else float(text)), j
    v, i = value(0)
    i = skip(i)
    if i != n:
        raise JSONDecodeError("Extra data", s, i)
    return v

def dump(obj, fp, **kw):
    fp.write(dumps(obj, **kw))

def load(fp):
    return loads(fp.read())
