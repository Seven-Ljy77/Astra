/*
 * mandel.c: 用字符画出Mandelbrot集 (double运算, 与mandel.py的输出相同)
 * 用法: gcc /home/demo/mandel.c -o mandel && ./mandel [行数]
 */
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	int rows = argc > 1 ? atoi(argv[1]) : 23;
	if (rows < 2 || rows > 200) {
		fprintf(stderr, "mandel: rows must be between 2 and 200\n");
		return 1;
	}
	int cols = rows * 3;
	const char *shades = " .:-=+*#%@";
	for (int r = 0; r < rows; r++) {
		char line[601];
		int end = 0;             /* 去掉行末的空格 */
		double y = ((double)r / (rows - 1) - 0.5) * 2.4;
		for (int c = 0; c < cols; c++) {
			double x = (double)c / (cols - 1) * 3.2 - 2.3, a = 0, b = 0;
			int n = 0;
			while (a * a + b * b < 4 && n < 60) {
				double t = a * a - b * b + x;
				b = 2 * a * b + y;
				a = t;
				n++;
			}
			line[c] = shades[n / 3 < 9 ? n / 3 : 9];
			if (line[c] != ' ')
				end = c + 1;
		}
		line[end] = 0;
		puts(line);
	}
	return 0;
}
