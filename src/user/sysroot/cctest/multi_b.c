/* 多文件程序的第二个文件, 见multi_a.c */
extern int shared;
static int counter = 2;
static int helper(void) { return 200; }
int b_value = 42;

int b_func(int x)
{
	shared += x;
	return shared + helper();
}

int b_counter(void)
{
	return counter;
}
