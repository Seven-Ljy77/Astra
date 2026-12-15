# 字符串: 方法、切片、转义、UTF-8、格式化
s = "Hello, World"
print(s[0], s[-1], s[2:5], s[::-1], s[::2], s[-5:], s[100:], s[5:2], len(s))
print(s.upper(), s.lower(), s.swapcase(), s.title(), "hELLO wORLD".capitalize(), "a-b c".title())
print(s.find("o"), s.rfind("o"), s.find("z"), s.index("W"), s.count("l"), s.replace("l", "L", 2), s.startswith("Hell"), s.endswith(("x", "ld")))
print(repr("a\tb\n'\"\\ \x00\x7f"), repr("it's"), repr('say "hi"'), "\x41中\U0001f600\101")
print("  a b  c ".split(), "a,b,,c".split(","), "a b c d".split(" ", 2), "a b c d".rsplit(None, 2), "a,b,c".rsplit(",", 1), "".split(), "".split(","))
print("a\nb\r\nc".splitlines(), "a=b=c".partition("="), "a=b=c".rpartition("="), "abc".partition("x"))
print("[" + "xx hi xx".strip("x") + "]", "[" + "  hi ".lstrip() + "]", "[" + "  hi ".rstrip() + "]")
print("-".join(["a", "b", "c"]), "".join(map(str, range(5))), "ab" * 3, 2 * "xy", "x" * -1)
print("7".zfill(3), "-7".zfill(4), "ab".ljust(5, ".") + "|", "ab".rjust(5) + "|", "ab".center(5, "*"), "abc".center(6, "*"))
print("abc".isalpha(), "ab1".isalnum(), "123".isdigit(), " \t".isspace(), "Abc".isupper(), "abc".islower(), "".isalpha(), "Ab Cd".istitle(), "a_1".isidentifier())
t = "中文abc字符串"
print(t, len(t), t[0], t[1:4], t[::-1], t.find("字"), t.index("c"), list(t)[:3], ord("中"), chr(25991), t.center(12, "*"))
print("中文" in t, "x" in t, "" in t, "abc" < "abd", "a" < "B", "Z" < "a", "中" > "z")
print("%d %5d|%-5d|%05d %+d %x %X %#x %o %s %r %c %%" % (42, 42, 42, 42, 42, 255, 255, 255, 8, "s", "r", "c"))
print("%(a)s-%(b)03d" % {"a": 1, "b": 2}, "%s" % (1,), "%s" % [1, 2], "%.2f%%" % 12.345, "%*d" % (5, 3), "%.3s" % "abcdef")
print("{} {}".format(1, 2), "{1} {0}".format(1, 2), "{a} {b[0]} {c.real}".format(a=1, b=[5], c=7), "{:>5}|{:<5}|{:^5}".format(1, 2, 3), "{{}}".format())
print("{0!r:>6} {1:.{2}f}".format("a", 3.14159, 2))
n, x, w = 1234567, 3.14159, 10
print(f"{n:,} {n:_} {x:.2f} {x:{w}.3f} {n:x} {n:#b} {n!r:>10} {'a' + 'b'} {x=:.1f} {n = } {{}}")
print(f"{1234567.891:,.2f} {0.256:.1%} {-5:05d} {5:+d} {5: d} {'x':*^7} {True} {True:d} {None} {[1, 'a']}")
print(f"{'nested ' + f'{n}'} {n if n > 5 else 0} {(lambda a: a * 2)(4)} {dict(a=1)['a']}")
print(f"{12345.678:g} {1e10:g} {1e-5:g} {0.0001:g} {123456789.0:g} {3.0} {3.0:.3} {1234567.0:.3} {1e20} {100000.0:.1f}")
print(f"{0xdeadbeef:_x} {1234:08,} {-1234:08,} {1e6:,} {12345:>+10,}|")
print("abcabc".translate(str.maketrans("ab", "xy", "c")), "a\tb".expandtabs(4), "prefix-x".removeprefix("prefix-"), "x.py".removesuffix(".py"))
print(str(12) + str(1.5) + str(None) + str([1, "x"]) + str((1,)) + str({}) + str(set()))
print(ascii("中a"), "aXbXc".replace("X", ""), "abc".replace("", "-"), "aaa".replace("a", "b", 2))
r = r"raw\n" "concat" 'more' """triple
line"""
print(r)
for f in (lambda: "a" + 1, lambda: "abc"[10], lambda: "a" - "b", lambda: "%d" % "x", lambda: "%d %d" % (1,), lambda: "%d" % (1, 2), lambda: "{}".format(), lambda: "abc".index("z"), lambda: f"{'a':d}", lambda: ",".join([1]), lambda: int("x")):
    try:
        print(f())
    except Exception as e:
        print(type(e).__name__, e)
print([(c, c.isalpha(), c.isalnum()) for c in "中é×，。“”—…（π1a "], "中文abc1".isalnum(), "中文，".isalpha())
