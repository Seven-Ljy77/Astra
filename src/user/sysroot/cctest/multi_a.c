/* 多文件程序 (与multi_b.c一起编译): extern全局变量、跨文件函数调用、两个文件里同名的static函数和变量互不影响 */
#include "check.h"

int shared = 10;
static int counter = 1;
static int helper(void) { return 100; }
int b_func(int x);
int b_counter(void);
extern int b_value;

int main(void)
{
	CHECK(helper(), 100);
	CHECK(b_func(5), 15 + 200);
	CHECK(shared, 15);          /* b_func修改了shared */
	CHECK(counter, 1);
	CHECK(b_counter(), 2);
	CHECK(b_value, 42);
	DONE();
}
