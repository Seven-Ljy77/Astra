/* 控制流: if/else、循环、break/continue、switch(含fallthrough、default、范围)、goto、嵌套 */
#include "check.h"

static int classify(int n)
{
	switch (n) {
	case 0:
		return 100;
	case 1:
	case 2:
		return 200;
	case 3:
		n += 10;
		/* fallthrough */
	case 4:
		return n;
	case 10 ... 20:
		return 300;
	case -5:
		return -5;
	default:
		return -1;
	}
}

static int char_kind(char c)
{
	switch (c) {
	case 'a': return 1;
	case 200: return 2;
	}
	return 0;
}

static long lswitch(long v)
{
	switch (v) {
	case 0x100000000L: return 1;
	case -1: return 2;
	}
	return 3;
}

static int collatz(int n)
{
	int steps = 0;
	while (n != 1) {
		if (n % 2 == 0)
			n /= 2;
		else
			n = 3 * n + 1;
		steps++;
	}
	return steps;
}

int main(void)
{
	int s = 0;
	for (int i = 0; i < 10; i++)
		s += i;
	CHECK(s, 45);

	s = 0;
	for (int i = 0; i < 100; i++) {
		if (i % 2)
			continue;
		if (i > 10)
			break;
		s += i;
	}
	CHECK(s, 30);

	int i = 0;
	while (i < 5)
		i++;
	CHECK(i, 5);

	i = 10;
	do {
		i--;
	} while (i > 100);
	CHECK(i, 9);

	int n = 0;
	for (;;) {
		if (++n == 7)
			break;
	}
	CHECK(n, 7);

	/* 嵌套循环中的break只跳出一层 */
	int cnt = 0;
	for (int a = 0; a < 5; a++)
		for (int b = 0; b < 5; b++) {
			if (b > a)
				break;
			cnt++;
		}
	CHECK(cnt, 15);

	CHECK(classify(0), 100);
	CHECK(classify(2), 200);
	CHECK(classify(3), 13);
	CHECK(classify(4), 4);
	CHECK(classify(15), 300);
	CHECK(classify(20), 300);
	CHECK(classify(21), -1);
	CHECK(classify(-5), -5);
	CHECK(char_kind('a'), 1);
	CHECK(char_kind((char)200), 2);
	CHECK(lswitch(0x100000000L), 1);
	CHECK(lswitch(-1), 2);
	CHECK(lswitch(0xffffffffL), 3);

	/* switch里的break和循环里的continue */
	int odd = 0;
	for (int k = 0; k < 6; k++) {
		switch (k % 2) {
		case 0:
			continue;
		default:
			break;
		}
		odd++;
	}
	CHECK(odd, 3);

	/* goto */
	int g = 0;
again:
	g++;
	if (g < 4)
		goto again;
	CHECK(g, 4);
	goto skip;
	g = 100;
skip:
	CHECK(g, 4);

	CHECK(collatz(27), 111);

	/* 短路求值 */
	int side = 0;
	if (0 && (side = 1)) {}
	CHECK(side, 0);
	if (1 || (side = 1)) {}
	CHECK(side, 0);
	if (1 && (side = 2)) {}
	CHECK(side, 2);

	/* 很长的函数体: 检查条件分支的跳转范围不受±4KB限制 */
	int acc = 0;
	for (int k = 0; k < 3; k++) {
		if (k >= 0) {
#define BLOCK acc += k * 3 + 1; acc ^= 0x55; acc -= 2;
#define BLOCK10 BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK
			BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10
			BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10 BLOCK10
		}
	}
	CHECK(acc, 32);
	DONE();
}
