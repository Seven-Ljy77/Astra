/* 整数运算: 优先级、各种宽度与符号、类型转换、移位、比较、溢出回绕 */
#include "check.h"
#include <limits.h>

int g_int = -7;
unsigned g_uint = 4000000000u;
long g_long = -1;

int main(void)
{
	CHECK(1 + 2 * 3, 7);
	CHECK((1 + 2) * 3, 9);
	CHECK(10 - 3 - 2, 5);
	CHECK(100 / 7, 14);
	CHECK(100 % 7, 2);
	CHECK(-7 / 2, -3);
	CHECK(-7 % 2, -1);
	CHECK(7 / -2, -3);
	CHECK(1 << 10, 1024);
	CHECK(-16 >> 2, -4);
	CHECK(0xf0 | 0x0f, 255);
	CHECK(0xff & 0x3c, 0x3c);
	CHECK(0xff ^ 0x0f, 0xf0);
	CHECK(~0, -1);
	CHECK(!0, 1);
	CHECK(!5, 0);
	CHECK(-(-3), 3);
	CHECK(+4, 4);

	/* 比较与逻辑 */
	CHECK(3 < 4, 1);
	CHECK(4 <= 4, 1);
	CHECK(5 > 6, 0);
	CHECK(6 >= 7, 0);
	CHECK(2 == 2, 1);
	CHECK(2 != 2, 0);
	CHECK(1 && 2, 1);
	CHECK(0 || 0, 0);
	CHECK(0 || 3, 1);
	CHECK(-1 < 0u, 0);           /* -1转换成unsigned */
	CHECK(-1L < 0u, 1);          /* unsigned int转换成long */
	CHECK(g_int < 0, 1);
	CHECK(g_uint > 3000000000u, 1);
	CHECK(g_uint / 2, 2000000000);

	/* 溢出与回绕 */
	int big = INT_MAX;
	CHECK(big + 1 == INT_MIN, 1);
	unsigned u = 0;
	CHECK(u - 1, 4294967295u);
	CHECK(UINT_MAX + 1u, 0);
	CHECK((unsigned char)300, 44);
	CHECK((signed char)200, -56);
	CHECK((short)70000, 4464);
	CHECK((unsigned short)-1, 65535);
	CHECK((int)4294967295u, -1);
	CHECK((long)(int)-5, -5);
	CHECK((unsigned long)(unsigned)-1, 4294967295ul);
	CHECK((long)-1u, 4294967295l);
	CHECK((_Bool)256, 1);
	CHECK((_Bool)0, 0);
	CHECK(LONG_MAX, 9223372036854775807L);
	CHECK(g_long * 3, -3);

	/* char是无符号的 */
	char c = 200;
	CHECK(c, 200);
	CHECK(c > 100, 1);
	signed char sc = -3;
	CHECK(sc * 2, -6);

	/* 整数提升 */
	unsigned char a = 250, b = 10;
	CHECK(a + b, 260);
	unsigned short us = 65535;
	CHECK(us * us, -131071);     /* 提升为int后相乘 (int溢出, 在32位补码下回绕) */
	CHECK(sizeof(a + b), 4);
	CHECK(sizeof(1L + 1), 8);
	CHECK(sizeof(char), 1);
	CHECK(sizeof(short), 2);
	CHECK(sizeof(int), 4);
	CHECK(sizeof(long), 8);
	CHECK(sizeof(long long), 8);
	CHECK(sizeof(void *), 8);

	/* 32位运算的结果要截断 */
	int x = 0x40000000;
	CHECK(x * 4, 0);
	CHECK(x << 1, INT_MIN);
	unsigned ux = 0x80000000u;
	CHECK(ux >> 31, 1);
	CHECK(ux << 1, 0);
	CHECK((int)ux >> 31, -1);
	long lx = 1;
	CHECK(lx << 40, 1099511627776L);
	CHECK(1u << 31, 2147483648u);

	/* 复合赋值、自增自减 */
	int i = 5;
	i += 3; CHECK(i, 8);
	i -= 10; CHECK(i, -2);
	i *= -4; CHECK(i, 8);
	i /= 3; CHECK(i, 2);
	i %= 2; CHECK(i, 0);
	i = 6; i <<= 2; CHECK(i, 24);
	i >>= 3; CHECK(i, 3);
	i |= 8; CHECK(i, 11);
	i &= 9; CHECK(i, 9);
	i ^= 1; CHECK(i, 8);
	CHECK(i++, 8);
	CHECK(i, 9);
	CHECK(++i, 10);
	CHECK(i--, 10);
	CHECK(--i, 8);
	unsigned char uc = 255;
	uc++;
	CHECK(uc, 0);
	uc += 300;
	CHECK(uc, 44);
	short sh = 32767;
	sh++;
	CHECK(sh, -32768);

	/* 条件、逗号 */
	CHECK(1 ? 2 : 3, 2);
	CHECK(0 ? 2 : 3, 3);
	CHECK((i = 1, i + 1), 2);
	CHECK(i > 0 ? -1 : 1u, 4294967295u);

	/* 常量: 进制与后缀 */
	CHECK(0x7fffffff, 2147483647);
	CHECK(017, 15);
	CHECK(0b101, 5);
	CHECK('a', 97);
	CHECK('\n', 10);
	CHECK('\x41', 65);
	CHECK('\101', 65);
	CHECK('\0', 0);
	CHECK(sizeof(0x80000000), 4);   /* 不能用int表示, 是unsigned int */
	CHECK(sizeof(2147483648), 8);   /* 十进制常量是long */
	CHECK(sizeof('a'), 4);

	/* 除法的符号 */
	long n = -9;
	CHECK(n / 4, -2);
	CHECK(n % 4, -1);
	unsigned long un = 9;
	CHECK(un / 4, 2);
	CHECK(-9 / 4u, 1073741821);
	DONE();
}
