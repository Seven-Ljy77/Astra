# 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
# 用字符画出Mandelbrot集: python /home/demo/mandel.py [行数]
import sys

rows = int(sys.argv[1]) if len(sys.argv) > 1 else 23
cols = rows * 3
shades = " .:-=+*#%@"
for r in range(rows):
    y = (r / (rows - 1) - 0.5) * 2.4
    line = ""
    for c in range(cols):
        x = c / (cols - 1) * 3.2 - 2.3
        a = b = 0.0
        n = 0
        while a * a + b * b < 4 and n < 60:
            a, b = a * a - b * b + x, 2 * a * b + y
            n += 1
        line += shades[min(n // 3, 9)]
    print(line.rstrip())
