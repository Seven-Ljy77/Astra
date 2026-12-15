/* 初始化: 全局与局部的标量/数组/结构体初始化、指定初始化器、全局指针重定位、static局部、字符串数组 */
#include "check.h"
#include <string.h>

int gi = 5;
int gz;                       /* 零初始化 (bss) */
long gl = -1234567890123L;
char gs[] = "global";
char gs8[8] = "ab";
int garr[10] = {1, 2, 3};
int gdes[5] = {[3] = 7, [1] = 9};
short gshort[] = {1, -1, 300};
int *gp = &garr[2];
char *gstr = "pointer";
char *gstrs[] = {"a", "bc", "def", 0};
int gmat[2][3] = {{1, 2, 3}, {4, 5, 6}};
struct pt { int x, y; } gpt = {.y = 2, .x = 1};
struct pt gpts[] = {{1, 1}, {2, 2}, {3, 3}};
struct rec { char name[8]; int *ref; struct pt pos; } grec = {"rec", &gi, {5, 6}};
long gaddr_diff = (long)(&garr[5] - &garr[0]);
int *gp_end = garr + 10;
const int gconst = 2 * 3 + 1;
unsigned char gbytes[] = {0xff, 0x80, 1};
int gcount = sizeof(garr) / sizeof(garr[0]);

static int sum_static(int x)
{
	static int total;
	static int calls = 10;
	total += x;
	calls++;
	return total + calls;
}

int main(void)
{
	CHECK(gi, 5);
	CHECK(gz, 0);
	CHECK(gl, -1234567890123L);
	CHECK(sizeof(gs), 7);
	CHECK(strcmp(gs, "global"), 0);
	CHECK(gs8[1], 'b');
	CHECK(gs8[7], 0);
	CHECK(garr[2], 3);
	CHECK(garr[9], 0);
	CHECK(gdes[1], 9);
	CHECK(gdes[3], 7);
	CHECK(gdes[4], 0);
	CHECK(sizeof(gshort), 6);
	CHECK(gshort[1], -1);
	CHECK(gshort[2], 300);
	CHECK(*gp, 3);
	CHECK(strcmp(gstr, "pointer"), 0);
	CHECK(gstrs[2][2], 'f');
	CHECK(gstrs[3] == 0, 1);
	CHECK(gmat[1][2], 6);
	CHECK(gpt.x * 10 + gpt.y, 12);
	CHECK(gpts[2].y, 3);
	CHECK(sizeof(gpts), 24);
	CHECK(strcmp(grec.name, "rec"), 0);
	CHECK(*grec.ref, 5);
	CHECK(grec.pos.y, 6);
	CHECK(gaddr_diff, 5);
	CHECK(gp_end - garr, 10);
	CHECK(gconst, 7);
	CHECK(gbytes[0] + gbytes[1], 383);
	CHECK(gcount, 10);

	int la[5] = {1, 2};
	CHECK(la[1], 2);
	CHECK(la[4], 0);
	int lb[] = {4, 5, 6, 7};
	CHECK(sizeof(lb), 16);
	char ls[10] = "hi";
	CHECK(ls[1], 'i');
	CHECK(ls[9], 0);
	char lt[] = "hello";
	CHECK(sizeof(lt), 6);
	struct pt lp = {7};
	CHECK(lp.x, 7);
	CHECK(lp.y, 0);
	struct pt lps[2] = {[1].x = 3};
	CHECK(lps[1].x, 3);
	CHECK(lps[0].x + lps[0].y + lps[1].y, 0);
	int lm[2][2] = {1, 2, 3, 4};   /* 省略内层花括号 */
	CHECK(lm[1][0], 3);
	int scalar = {9};
	CHECK(scalar, 9);
	char *lstrs[] = {"x", "yy"};
	CHECK(lstrs[1][1], 'y');
	int big[100] = {0};
	big[99] = 1;
	CHECK(big[50] + big[99], 1);

	CHECK(sum_static(1), 12);
	CHECK(sum_static(2), 15);

	for (int i = 0; i < 3; i++) {
		int fresh = 0;   /* 每次进入都重新初始化 */
		fresh += i;
		CHECK(fresh, i);
	}
	DONE();
}
