/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once
#include "../arch/type.h"

/* 系统调用号 */

#define SYS_brk 1               // 调整堆边界
#define SYS_mmap 2              // 创建内存映射
#define SYS_munmap 3            // 解除内存映射
#define SYS_fork 4              // 进程复制
#define SYS_wait 5              // 等待子进程退出
#define SYS_exit 6              // 进程退出
#define SYS_sleep 7             // 进程睡眠一段时间
#define SYS_getpid 8            // 获取当前进程的ID
#define SYS_exec 9              // 执行ELF文件
#define SYS_open 10             // 打开文件
#define SYS_close 11            // 关闭文件
#define SYS_read 12             // 读取文件
#define SYS_write 13            // 写入文件
#define SYS_lseek 14            // 移动读写指针
#define SYS_dup 15              // 复制文件权限
#define SYS_fstat 16            // 获取文件状态信息
#define SYS_get_dentries 17     // 获取目录下所有有效目录项
#define SYS_mkdir 18            // 创建目录文件
#define SYS_chdir 19            // 切换工作目录
#define SYS_print_cwd 20        // 打印工作目录的绝对路径
#define SYS_link 21             // 建立硬链接
#define SYS_unlink 22           // 解除硬链接

/* 以下是Lab7的磁盘/缓冲系统测试专用的系统调用 (非教师lab9定义, 为了保留lab7的测试能力而保留) */
#define SYS_alloc_block 23      // 从data_bitmap申请1个block (测试data_bitmap_alloc)
#define SYS_free_block 24       // 向data_bitmap释放1个block (测试data_bitmap_free)
#define SYS_alloc_inode 25      // 从inode_bitmap申请1个inode (测试inode_bitmap_alloc)
#define SYS_free_inode 26       // 向inode_bitmap释放1个inode (测试inode_bitmap_free)
#define SYS_show_bitmap 27      // 输出目标bitmap的状态
#define SYS_get_block 28        // 获取1个描述block的buffer (测试buffer_get)
#define SYS_read_block 29       // 将buf->data拷贝到用户空间
#define SYS_write_block 30      // 基于用户地址空间更新buffer->data并写入磁盘 (测试buffer_write)
#define SYS_put_block 31        // 释放1个描述block的buffer (测试buffer_put)
#define SYS_show_buffer 32      // 输出buffer链表的状态
#define SYS_flush_buffer 33     // 释放非活跃链表中buffer持有的物理内存资源 (测试buffer_freemem)

#define SYS_print_str 34        // 打印字符串 (lab7测试时文件系统尚未提供标准输出, 所以单独保留)

#define SYS_memstat 35          // 获取内存统计信息 (空闲页数、写时复制/懒分配缺页次数)
#define SYS_pipe 36             // 创建管道
#define SYS_dup2 37             // 复制文件描述符到指定编号
#define SYS_getcwd 38           // 获取工作目录的绝对路径

#define SYS_consmode 39         // 切换控制台的原始/行模式

#define SYS_schedstat 40        // 读取进程的调度统计信息
#define SYS_nice 41             // 设置基础优先级

#define SYS_cons_wait 42        // 带超时地等待控制台输入

#define SYS_uname 43            // 系统信息
#define SYS_procinfo 44         // 按进程表槽位读取进程信息
#define SYS_statfs 45           // 文件系统容量信息
#define SYS_kill 46             // 发送信号 (原来只能终止进程)
#define SYS_uptime 47           // 开机以来的时钟滴答数
#define SYS_waitpid 48          // 等待指定子进程, 可以不阻塞
#define SYS_signal 49           // 设置信号的处理方式
#define SYS_sigreturn 50        // 信号处理函数返回 (只由用户库的__sigreturn调用)
#define SYS_setpgid 51          // 设置进程组
#define SYS_tcsetpgrp 52        // 设置控制台的前台进程组
#define SYS_sync 53             // 让文件系统的当前事务立即提交 (Astra拓展九)
#define SYS_fsstat 54           // 文件系统统计: 读写盘次数、事务数等 (Astra拓展九)
#define SYS_crash 55            // 断电实验: 再写n次磁盘后停止写盘 (只在CRASH=1时有效)
#define SYS_clone 56            // 创建线程 (Astra拓展十二)
#define SYS_thread_exit 57      // 结束当前线程
#define SYS_thread_join 58      // 等待并回收同一进程的线程
#define SYS_gettid 59           // 当前线程号
#define SYS_futex 60            // 在用户地址上等待/唤醒, 用户态互斥锁与条件变量的基础
#define SYS_rename 61           // 原子地改名/替换文件 (Astra拓展)
#define SYS_panictest 62        // 触发一次内核panic (只在PANIC_TEST=1时提供)
#define SYS_socket 63           // 创建网络套接字 (Astra拓展十五)
#define SYS_sendto 64           // 发送一个报文
#define SYS_recvfrom 65         // 接收一个报文, 可以设置超时
#define SYS_netinfo 66          // 网络配置、统计与ARP缓存
#define SYS_bind 67             // 绑定本地端口
#define SYS_connect 68          // 建立TCP连接
#define SYS_listen 69           // 开始接受TCP连接
#define SYS_accept 70           // 取出一个新连接
#define SYS_shutdown 71         // 不再发送, 仍然可以接收

#define SYS_openpty 72          // 创建伪终端 (Astra拓展十八)
#define SYS_ttyctl 73           // 终端的控制操作

#define SYS_MAX_NUM 73

#define TTY_SETCTTY 1           // sys_ttyctl的操作 (用户态help.h中有同样的定义)
#define TTY_GWINSZ 2
#define TTY_SWINSZ 3
#define TTY_SIGNAL 4

#define WAIT_NOHANG 1           // sys_waitpid的选项: 没有已退出的子进程时立即返回0
#define WAIT_UNTRACED 2         // sys_waitpid的选项: 也报告被停止的子进程 (作业控制)

#define FUTEX_WAIT 0            // sys_futex的操作: *addr == val 时睡眠, 直到被唤醒
#define FUTEX_WAKE 1            // sys_futex的操作: 唤醒最多val个在addr上等待的线程

/* sys_memstat返回的信息 (用户态help.h中有同样的定义) */
typedef struct memstat {
    uint32 free_kernel_pages;   // 内核空间空闲页数
    uint32 free_user_pages;     // 用户空间空闲页数
    uint64 cow_faults;          // 累计的写时复制缺页次数
    uint64 lazy_faults;         // 累计的懒分配缺页次数
    uint32 total_kernel_pages;  // 内核空间总页数
    uint32 total_user_pages;    // 用户空间总页数
    uint32 cached_user_pages;   // 借给磁盘缓冲区的用户页数 (已计入free_user_pages)
} memstat_t;

/* sys_statfs返回的文件系统容量信息 (用户态help.h中有同样的定义) */
typedef struct statfs {
    uint32 block_size;          // 块大小 (字节)
    uint32 total_blocks;        // 数据区总块数
    uint32 free_blocks;         // 空闲数据块数
    uint32 total_inodes;        // inode总数
    uint32 free_inodes;         // 空闲inode数
} statfs_t;

/* sys_uname返回的系统信息 (用户态help.h中有同样的定义) */
typedef struct utsname {
    char sysname[16];           // 系统名称
    char nodename[16];          // 主机名
    char release[16];           // 版本号
    char version[32];           // 构建信息
    char machine[16];           // 硬件架构
    uint32 ncpu;                // CPU核数
} utsname_t;

/* 可以传入的最大字符串长度 */
#define STR_MAXLEN 127
