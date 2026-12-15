# 垃圾回收: 大量分配、循环引用、长字符串
class Node:
    def __init__(self, v): self.v = v; self.next = None; self.other = self
total = 0
for r in range(60):
    head = None
    for i in range(400):
        n = Node(i); n.next = head; head = n
    while head: total += head.v; head = head.next
print(total)
s = ""
for i in range(3000): s += str(i)
print(len(s), s[-10:])
parts = [chr(97 + i % 26) * (i % 50) for i in range(5000)]
print(len("".join(parts)), hash("a" * 100) == hash("a" * 100))
d = {}
for i in range(20000): d[str(i)] = [i]
print(len(d), d["19999"], sum(v[0] for v in d.values()))
for i in range(30): big = [0] * 100000; big[i] = i
print(len(big), big[29])
keep = [[i, str(i), (i, i + 0.5)] for i in range(5000)]
for i in range(20): tmp = [[j] * 10 for j in range(2000)]
print(all(k == [i, str(i), (i, i + 0.5)] for i, k in enumerate(keep)))
x = []
for i in range(100000): x = [x] if i % 500 else []
print(len(x))
