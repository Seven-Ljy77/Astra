// #include "sys.h"

// int main()
// {
//     // Lab4 测试保留为记录；Lab5 已更换系统调用编号。
//     // syscall(SYS_helloworld);
//     // Lab4 测试保留为记录；Lab5 已更换系统调用编号。
//     // syscall(SYS_helloworld);
//     while (1)
//         ;
//     return 0;
// }

// in initcode.c
#include "sys.h"

int main()
{
    int L[5];
    char* s = "hello, world"; 
    syscall(SYS_copyout, L);
    syscall(SYS_copyin, L, 5);
    syscall(SYS_copyinstr, s);
    while(1);
    return 0;
}