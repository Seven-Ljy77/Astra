/*
 * bench.c: 计算密集型的小基准 —— 素数筛、递归斐波那契、矩阵乘法、字符串处理, 每项输出一个校验值和耗时
 * test_14 用它比较 Astra gcc 和 GCC -O1 生成代码的运行速度 (时钟滴答为0.1秒)
 * 用法: gcc /home/demo/bench.c -o bench && ./bench [规模, 默认1; 各项的工作量与规模成正比]
 */
#include <astra.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fib(int n)
{
	return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

static long sieve(int n)
{
	char *composite = calloc(n + 1, 1);
	long sum = 0;
	for (int i = 2; i <= n; i++) {
		if (composite[i])
			continue;
		sum += i;
		for (long j = (long)i * i; j <= n; j += i)
			composite[j] = 1;
	}
	free(composite);
	return sum;
}

#define N 64
static int a[N][N], b[N][N], c[N][N];

static long matmul(int rounds)
{
	for (int i = 0; i < N; i++)
		for (int j = 0; j < N; j++) {
			a[i][j] = (i * 7 + j * 3) % 11 - 5;
			b[i][j] = (i * 5 + j * 13) % 17 - 8;
		}
	long trace = 0;
	for (int r = 0; r < rounds; r++) {
		for (int i = 0; i < N; i++)
			for (int j = 0; j < N; j++) {
				int s = 0;
				for (int k = 0; k < N; k++)
					s += a[i][k] * b[k][j];
				c[i][j] = s;
			}
		for (int i = 0; i < N; i++)
			trace += c[i][i];
		a[r % N][(r * 3) % N] += 1;
	}
	return trace;
}

static unsigned strwork(int rounds)
{
	char buf[256];
	unsigned h = 0;
	for (int r = 0; r < rounds; r++) {
		sprintf(buf, "round %d: %x-%s", r, r * 2654435761u, r % 2 ? "odd" : "even");
		size_t len = strlen(buf);
		for (size_t i = 0; i < len; i++)
			h = h * 31 + (unsigned char)buf[i];
		if (strstr(buf, "odd"))
			h ^= (unsigned)len;
	}
	return h;
}

static long t0;

static void lap(const char *name, long value)
{
	long t = uptime();
	printf("%-8s %12ld  (%ld ticks)\n", name, value, t - t0);
	t0 = t;
}

int main(int argc, char **argv)
{
	int scale = argc > 1 ? atoi(argv[1]) : 1;
	long start = t0 = uptime();
	long f = 0, s = 0;
	for (int i = 0; i < scale; i++)
		f += fib(25);
	lap("fib", f);
	for (int i = 0; i < scale; i++)
		s += sieve(300000);
	lap("sieve", s);
	lap("matmul", matmul(8 * scale));
	lap("strings", strwork(4000 * scale));
	printf("total %ld ticks\n", uptime() - start);
	return 0;
}
