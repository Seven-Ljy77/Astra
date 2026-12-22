/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab4 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/*
    proczero: 系统中第一个用户进程, 整个程序必须能放进一个页面 (见user.ld)

    make run                  默认(TEST=0): initcode -> fork + exec + wait -> /bin/sh
    make run PROG=test_2      启动/test/test_2 (test_1 ~ test_9, 来自src/user/test/test_*.c)
    make run TEST=<编号>      lab7/lab8的测试 (切换编号后请先 make clean):
        1: 读入superblock, 检验磁盘和缓冲系统的基本能力
        2: bitmap中资源申请和释放的正确性
        3: 缓冲系统的LRU管理逻辑
        4~7: Lab8的内核态自测, 见 src/kernel/fs/selftest.c
*/
#include "sys.h"

#ifndef INIT_PROG
#define INIT_PROG sh
#endif
#ifndef INIT_DIR
#define INIT_DIR bin
#endif
#define STR_(x) #x
#define STR(x) STR_(x)

#if TEST_CASE == 0

// 向标准输出(fd=1)打印字符串
static void print(const char *s)
{
    int len = 0;
    while (s[len] != '\0')
        len++;
    syscall(SYS_write, 1, len, s);
}

__attribute__((section(".text.main")))
int main()
{
    char path[] = "/" STR(INIT_DIR) "/" STR(INIT_PROG);  // 例如 /bin/sh、/test/test_1
    char arg0[] = STR(INIT_PROG);
    char arg1[] = "111";
    char arg2[] = "222";
    char arg3[] = "333";
    char *argv[] = {arg0, arg1, arg2, arg3, 0};

    /*
        先启动/sbin/update: 定期提交文件系统日志中的事务 (Astra拓展九)。
        它不会退出; 找不到这个程序时子进程直接退出, 不影响下面的程序
    */
    if (syscall(SYS_fork) == 0) {
        char upath[] = "/sbin/update";
        char uarg0[] = "update";
        char *uargv[] = {uarg0, 0};
        syscall(SYS_exec, upath, uargv);
        syscall(SYS_exit, 0);
    }

    int pid = syscall(SYS_fork);

    if (pid < 0) {
        print("initcode: fork fail!\n");
    } else if (pid == 0) {
        // 子进程: 打印将要执行的命令, 然后用exec变成测试程序
        print("run ");
        print(path);
        for (int i = 0; argv[i] != 0; i++) {
            print(" ");
            print(argv[i]);
        }
        print("\n\n======== test start  ========\n\n");
        // shell从用户的工作区/home开始 (Astra拓展二); 测试程序使用相对路径, 仍然从根目录开始
        if (arg0[0] == 's' && arg0[1] == 'h' && arg0[2] == '\0') {
            char home[] = "/home";
            syscall(SYS_chdir, home);
        }
        int ret = syscall(SYS_exec, path, argv);
        if (ret < 0) {
            print("initcode: exec fail!\n");
            syscall(SYS_exit, 1);
        }
    }

    /*
        proczero是所有孤儿进程的收养者 (proc.c的proc_reparent), 所以要一直wait下去:
        - 回收到自己启动的程序时, 根据它的退出状态打印测试结论;
        - 回收到被收养的孤儿时直接丢弃, 否则它们会永远停在ZOMBIE状态, 占着进程槽位和内存;
        - 没有任何子进程时wait立即返回-1, 此时睡眠1秒再试, 不空转占用CPU。
    */
    while (1) {
        unsigned int exit_state = 0;
        int ret = syscall(SYS_wait, &exit_state);
        if (ret < 0) {
            syscall(SYS_sleep, 10);
        } else if (ret == pid) {
            if (exit_state == 0)
                print("\n======== test sucess ========\n");
            else
                print("\n======== test fail   ========\n");
        }
    }
    return 0;
}

#elif TEST_CASE == 1

int main()
{
    syscall(SYS_print_str, "hello, world!\n");
    while (1)
        ;
}

#elif TEST_CASE == 2

#define NUM 20
#define N_BUFFER 8

int main()
{
    unsigned int block_num[NUM];
    unsigned int inode_num[NUM];

    for (int i = 0; i < NUM; i++)
        block_num[i] = syscall(SYS_alloc_block);

    syscall(SYS_flush_buffer, N_BUFFER);
    syscall(SYS_show_bitmap, 0);

    for (int i = 0; i < NUM; i += 2)
        syscall(SYS_free_block, block_num[i]);

    syscall(SYS_flush_buffer, N_BUFFER);
    syscall(SYS_show_bitmap, 0);

    for (int i = 1; i < NUM; i += 2)
        syscall(SYS_free_block, block_num[i]);

    syscall(SYS_flush_buffer, N_BUFFER);
    syscall(SYS_show_bitmap, 0);

    for (int i = 0; i < NUM; i++)
        inode_num[i] = syscall(SYS_alloc_inode);

    syscall(SYS_flush_buffer, N_BUFFER);
    syscall(SYS_show_bitmap, 1);

    for (int i = 0; i < NUM; i++)
        syscall(SYS_free_inode, inode_num[i]);

    syscall(SYS_flush_buffer, N_BUFFER);
    syscall(SYS_show_bitmap, 1);

    while (1)
        ;
}

#elif TEST_CASE == 3

#define PGSIZE 4096
#define N_BUFFER 8
#define BLOCK_BASE 5000

int main()
{
    char data[PGSIZE], tmp[PGSIZE];
    unsigned long long buffer[N_BUFFER];

    /*-------------一阶段测试: READ WRITE------------- */

    /* 准备字符串"ABCDEFGH" */
    for (int i = 0; i < 8; i++)
        data[i] = 'A' + i;
    data[8] = '\n';
    data[9] = '\0';

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-1 ");
    syscall(SYS_show_buffer);

    /* 向BLOCK_BASE写入字符 */
    buffer[0] = syscall(SYS_get_block, BLOCK_BASE);
    syscall(SYS_write_block, buffer[0], data);
    syscall(SYS_put_block, buffer[0]);

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-2 ");
    syscall(SYS_show_buffer);

    /* 清空内存副本, 确保后面从磁盘中重新读取 */
    syscall(SYS_flush_buffer, N_BUFFER);

    /* 读取BLOCK_BASE*/
    buffer[0] = syscall(SYS_get_block, BLOCK_BASE);
    syscall(SYS_read_block, buffer[0], tmp);
    syscall(SYS_put_block, buffer[0]);

    /* 比较写入的字符串和读到的字符串 */
    syscall(SYS_print_str, "\n");
    syscall(SYS_print_str, "write data: ");
    syscall(SYS_print_str, data);
    syscall(SYS_print_str, "read data: ");
    syscall(SYS_print_str, tmp);

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-3 ");
    syscall(SYS_show_buffer);

    /*-------------二阶段测试: GET PUT FLUSH------------- */

    /* GET */
    buffer[0] = syscall(SYS_get_block, BLOCK_BASE);
    buffer[3] = syscall(SYS_get_block, BLOCK_BASE + 3);
    buffer[7] = syscall(SYS_get_block, BLOCK_BASE + 7);
    buffer[2] = syscall(SYS_get_block, BLOCK_BASE + 2);
    buffer[4] = syscall(SYS_get_block, BLOCK_BASE + 4);

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-4 ");
    syscall(SYS_show_buffer);

    /* PUT */
    syscall(SYS_put_block, buffer[7]);
    syscall(SYS_put_block, buffer[0]);
    syscall(SYS_put_block, buffer[4]);

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-5 ");
    syscall(SYS_show_buffer);

    /* FLUSH */
    syscall(SYS_flush_buffer, 3);

    /* 查看此时的buffer_cache状态 */
    syscall(SYS_print_str, "\nstate-6 ");
    syscall(SYS_show_buffer);

    while (1)
        ;
}

#else

/* TEST=4~7是内核态自测, proczero只需要保持存活 */
int main()
{
    while (1)
        ;
}

#endif
