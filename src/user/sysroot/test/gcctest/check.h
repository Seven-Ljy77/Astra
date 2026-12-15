/* check.h: gcctest 测试程序共用的检查宏。每个测试最后调用 DONE(), 全部通过时输出 "PASS <文件> (<n> checks)" */
#include <stdio.h>

static int check_fails, check_count;

static void check_(long got, long want, const char *expr, const char *file, int line)
{
	check_count++;
	if (got != want) {
		check_fails++;
		printf("FAIL %s:%d: %s => %ld, want %ld\n", file, line, expr, got, want);
	}
}

#define CHECK(x, want) check_((long)(x), (long)(want), #x, __FILE__, __LINE__)
#define DONE() do { \
	if (check_fails) printf("FAILED %s: %d of %d checks\n", __FILE__, check_fails, check_count); \
	else printf("PASS %s (%d checks)\n", __FILE__, check_count); \
	return check_fails; } while (0)
