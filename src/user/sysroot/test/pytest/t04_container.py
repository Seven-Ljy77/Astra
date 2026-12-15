# 列表、元组、字典、集合
a = [5, 3, 8, 1]
a.append(7); a.extend([2, 2]); a.insert(1, 99); a += (4,)
print(a, a.pop(), a.pop(0), a.index(8), a.count(2), len(a))
a.remove(99); a.sort(); print(a); a.reverse(); print(a, a[1:3], a[::-2], a[-2:])
b = a[:]; b[1:3] = [10, 20, 30]; print(b); b[::2] = [0] * len(b[::2]); print(b); del b[1:3]; print(b); del b[0]; print(b)
b[1:1] = "xy"; print(b); del b[::2]; print(b); b[:] = []; print(b, [1, 2] + [3], [0] * 3, [[]] * 2)
print(sorted(["banana", "Apple", "cherry"], key=str.lower), sorted([3, 1, 2], reverse=True), sorted({"b": 1, "a": 2}))
people = [("Tom", 30), ("Ann", 25), ("Bob", 30), ("Eve", 25)]
print(sorted(people, key=lambda p: p[1]), sorted(people, key=lambda p: p[1], reverse=True))
print([1, 2] < [1, 3], [1, 2] == [1, 2], (1, 2) < (1, 2, 0), [1] != [2], (1, "a") == (1, "a"))
t = (1, 2, 3, 2)
print(t.index(2), t.count(2), t + (4,), t * 2, t[1:], (1,), (), tuple("ab"), hash((1, 2)) == hash((1, 2)))
x, y, *z = [1, 2, 3, 4]; print(x, y, z); *p, q = "abc"; print(p, q); (i, j), k = (1, 2), 3; print(i, j, k)
x, y = y, x; print(x, y); m = n = [1]; m.append(2); print(n); first, *_, last = range(10); print(first, last)
d = {"one": 1, "two": 2, 3: "three", (1, 2): [1]}
d["four"] = 4; d["one"] = 11; del d[3]; print(d, len(d), d.get("x"), d.get("x", 0), "two" in d, "zzz" not in d)
print(list(d), list(d.values()), list(d.items()), d.pop("two"), d.pop("nope", None), d.setdefault("k", []), d.setdefault("one", 0))
d.update(a=1, b=2); d.update({"c": 3}); d.update([("e", 5)]); print(d, d.popitem()); print({**d, "z": 0} | {"y": 1})
print(dict([(1, 2), (3, 4)]), dict(a=1), dict.fromkeys("abc", 0), dict(zip("xy", [1, 2])), {1: 2} == {1: 2.0})
for key, value in sorted({"q": 1, "w": 2}.items()):
    print(key, "=>", value)
s = {3, 1, 2}; s.add(5); s.discard(9); s.remove(3)
print(sorted(s), sorted(s | {7}), sorted(s & {1, 2}), sorted(s - {1}), sorted(s ^ {1, 9}), {1} < {1, 2}, {1, 2} == {2, 1}, set(), frozenset([1]))
print(len(set("mississippi")), {1, 2}.issubset({1, 2, 3}), {1, 2}.isdisjoint({3}), sorted({1, 2}.union([3], [4])), frozenset([1, 2]) == {1, 2}, {frozenset([1]): 5})
print([i * j for i in range(4) if i % 2 for j in range(3)], {k: v for k, v in zip("ab", (1, 2))}, sorted({i % 3 for i in range(10)}), [[c for c in r] for r in ("ab", "cd")])
print(list(range(5)), list(range(10, 0, -3)), range(0, 10, 2)[2], len(range(0, 10, 3)), 5 in range(0, 10, 5), range(3), range(10)[2:5], list(reversed(range(4))))
print(list(enumerate("ab", 1)), list(zip([1, 2, 3], "ab")), list(map(lambda a, b: a + b, [1, 2], [3, 4])), list(filter(None, [0, 1, "", "a"])), any([0, 1]), all([]), list(reversed([1, 2])))
r = [1, 2]; r.append(r); print(r); dd = {}; dd["me"] = dd; print(dd)
print(max("apple", "fig", key=len), min([], default="none"), max([(1, "b"), (1, "a")]), sum([[1], [2]], []))
big = {i: i * i for i in range(1000)}
for i in range(0, 1000, 2):
    del big[i]
print(len(big), sum(big.values()), list(big)[:5])
for i in range(0, 1000, 2):
    big[i] = 0
print(len(big), list(big)[-2:], list(big)[0])
for f in (lambda: [1][5], lambda: {}["k"], lambda: {[1]: 2}, lambda: [1].remove(3), lambda: (1, 2)[9], lambda: [] + (), lambda: [3, "a"].sort(), lambda: [].pop(), lambda: {1}.remove(2), lambda: len(5), lambda: len(1, 2), lambda: iter(5)):
    try:
        print(f())
    except Exception as e:
        print(type(e).__name__, e)
def bad(code):
    try:
        exec(code)
    except Exception as e:
        print(type(e).__name__, e)
bad("a, b = 1"); bad("a, b = 1, 2, 3"); bad("a, b = [1]"); bad("a, *b, c = [1]"); bad("x = (1, 2); x[0] = 5")
bad("d = {1: 1}\nfor k in d: d[k + 1] = 1")
