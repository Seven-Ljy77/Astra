/* 杂项: 语句表达式中的类型、const/volatile、sizeof的各种形式、强制转换与函数指针、长表达式寄存器压力、全局函数指针表 */
#include "check.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct {
	int id;
	const char *name;
	int (*fn)(int);
} Cmd;

static int inc(int x) { return x + 1; }
static int neg(int x) { return -x; }

static Cmd cmds[] = {
	{1, "inc", inc},
	{2, "neg", neg},
};

static int deep(int a, int b, int c, int d)
{
	return ((a + b) * (c - d) + (a * b - c * d) * ((a ^ b) | (c & d))) / ((a % 7) + 1);
}

int main(void)
{
	const int ci = 5;
	volatile int vi = 6;
	CHECK(ci + vi, 11);
	CHECK(sizeof(int[10]), 40);
	CHECK(sizeof(char *[3]), 24);
	int arr[7];
	CHECK(sizeof arr / sizeof *arr, 7);
	CHECK(sizeof(cmds) / sizeof(cmds[0]), 2);
	CHECK(cmds[1].fn(cmds[0].fn(4)), -5);
	CHECK(cmds[1].name[0], 'n');

	uint8_t u8 = 255;
	int8_t i8 = -128;
	uint16_t u16 = 65535;
	int32_t i32 = -1;
	uint64_t u64 = 18446744073709551615ul;
	CHECK(u8 + 1, 256);
	CHECK(i8 - 1, -129);
	CHECK(u16 + i8, 65407);
	CHECK(i32 == -1, 1);
	CHECK(u64 == (uint64_t)-1, 1);
	CHECK(u64 > 0, 1);
	bool flag = 42;
	CHECK(flag, 1);
	flag = !flag;
	CHECK(flag, 0);

	CHECK(deep(3, 5, 7, 2), 11);
	CHECK(deep(10, 20, 30, 40), -7575);
	int t = 1;
	int expr = ((((t + 1) * 2 + 3) * 4 + 5) * 6 + ((t + 2) * (t + 3) + (t + 4) * (t + 5))) - ((t * 7) + (t * 8) + (t * 9));
	CHECK(expr, 216);

	int (*fp)(int) = (int (*)(int))inc;
	CHECK(fp(1), 2);
	long lv = (long)inc;
	CHECK(((int (*)(int))lv)(9), 10);

	/* 多个赋值、链式赋值 */
	int a, b, c;
	a = b = c = 3;
	CHECK(a + b + c, 9);

	/* 数组下标为表达式、指针比较 */
	int v[4] = {1, 2, 3, 4};
	int idx = 0;
	v[idx++] = v[2] * 10;
	CHECK(idx, 1);
	CHECK(v[0], 30);
	CHECK(v[v[1] + 1], 4);

	/* 字符串与转义 */
	const char *esc = "\t\\\"\'\x7f\101";
	CHECK(esc[0], 9);
	CHECK(esc[1], '\\');
	CHECK(esc[2], '"');
	CHECK(esc[3], '\'');
	CHECK(esc[4], 127);
	CHECK(esc[5], 'A');
	DONE();
}
