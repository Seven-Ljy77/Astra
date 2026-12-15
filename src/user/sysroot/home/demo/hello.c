/* hello.c: 最简单的C程序。在Astra里编译运行:  gcc /home/demo/hello.c -o hello && ./hello */
#include <stdio.h>

int main(int argc, char **argv)
{
	printf("hello, world!\n");
	for (int i = 0; i < argc; i++)
		printf("argv[%d] = %s\n", i, argv[i]);
	return 0;
}
