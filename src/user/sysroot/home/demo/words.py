# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
# 统计单词出现次数: python /home/demo/words.py 文件...   或   cat 文件 | python /home/demo/words.py
import sys
from collections import Counter

counts = Counter()
for name in sys.argv[1:] or ["-"]:
    with sys.stdin if name == "-" else open(name) as f:
        for line in f:
            counts.update("".join(c if c.isalnum() or c == "_" else " " for c in line).split())
for word, n in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0]))[:10]:
    print(f"{n:5} {word}")
