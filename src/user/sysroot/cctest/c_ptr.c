/* 指针与数组: 指针算术、多维数组、指针的指针、数组参数、字符串 */
#include "check.h"

int arr[5] = {10, 20, 30, 40, 50};
int grid[3][4];
char *names[] = {"zero", "one", "two"};

static int sum(int *a, int n)
{
	int s = 0;
	for (int i = 0; i < n; i++)
		s += a[i];
	return s;
}

static void set(int *p, int v)
{
	*p = v;
}

static int sum2d(int g[][4], int rows)
{
	int s = 0;
	for (int i = 0; i < rows; i++)
		for (int j = 0; j < 4; j++)
			s += g[i][j];
	return s;
}

static void swap(int **a, int **b)
{
	int *t = *a;
	*a = *b;
	*b = t;
}

int main(void)
{
	int *p = arr;
	CHECK(*p, 10);
	CHECK(*(p + 2), 30);
	CHECK(p[4], 50);
	CHECK(2[arr], 30);
	CHECK(&arr[3] - &arr[0], 3);
	CHECK(&arr[4] - p, 4);
	p += 3;
	CHECK(*p, 40);
	CHECK(*p--, 40);
	CHECK(*p, 30);
	CHECK(*++p, 40);
	CHECK(p > arr, 1);
	CHECK(p == &arr[3], 1);
	CHECK(sizeof(arr), 20);
	CHECK(sizeof(arr) / sizeof(arr[0]), 5);
	CHECK(sizeof(p), 8);
	CHECK(sum(arr, 5), 150);

	int x = 1;
	set(&x, 42);
	CHECK(x, 42);
	int *px = &x;
	int **ppx = &px;
	**ppx = 7;
	CHECK(x, 7);

	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 4; j++)
			grid[i][j] = i * 10 + j;
	CHECK(grid[2][3], 23);
	CHECK(sizeof(grid), 48);
	CHECK(sizeof(grid[0]), 16);
	CHECK(*(*(grid + 1) + 2), 12);
	CHECK(sum2d(grid, 3), 0 + 1 + 2 + 3 + 10 + 11 + 12 + 13 + 20 + 21 + 22 + 23);
	int (*row)[4] = grid + 1;
	CHECK((*row)[3], 13);
	CHECK(row[1][0], 20);

	int local[3][2] = {{1, 2}, {3, 4}, {5, 6}};
	CHECK(local[1][1], 4);
	CHECK(local[2][0], 5);

	int a = 1, b = 2;
	int *pa = &a, *pb = &b;
	swap(&pa, &pb);
	CHECK(*pa, 2);
	CHECK(*pb, 1);

	CHECK(names[1][1], 'n');
	CHECK(*names[2], 't');
	char *s = "hello";
	CHECK(s[4], 'o');
	CHECK(s[5], 0);
	CHECK(sizeof("hello"), 6);
	char buf[] = "abc";
	CHECK(sizeof(buf), 4);
	buf[0] = 'x';
	CHECK(buf[0], 'x');
	CHECK("xyz"[1], 'y');

	/* void* 与 字节指针 */
	long big = 0x0102030405060708L;
	unsigned char *bp = (unsigned char *)&big;
	CHECK(bp[0], 8);      /* 小端 */
	CHECK(bp[7], 1);
	void *vp = &big;
	CHECK(*(long *)vp, 0x0102030405060708L);
	short *sp = (short *)vp;
	CHECK(sp[1], 0x0506);
	CHECK((char *)(sp + 1) - (char *)sp, 2);

	/* 空指针 */
	int *np = 0;
	CHECK(np == 0, 1);
	CHECK(!np, 1);
	CHECK(np ? 1 : 2, 2);

	/* 指针与整数的转换 */
	long addr = (long)&arr[1];
	CHECK(*(int *)(addr + 4), 30);
	DONE();
}
