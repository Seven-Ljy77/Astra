/* 编译错误: 使用未声明的变量 */
int main(void)
{
	int a = 1;
	return a + bogus;
}
