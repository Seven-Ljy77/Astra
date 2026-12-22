/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#ifndef __HELP_H__
#define __HELP_H__

/* 类型定义 */

typedef char                       int8;
typedef short                      int16;
typedef int                        int32;
typedef long long                  int64;
typedef unsigned char              uint8;
typedef unsigned short             uint16;
typedef unsigned int               uint32;
typedef unsigned long long         uint64;
typedef enum {false = 0, true = 1} bool;

#ifndef NULL
#define NULL ((void*)0)
#endif

/* 其他定义 */

#define PGSIZE 4096            // 内存页面大小
#define BLOCKSIZE 4096         // 磁盘块大小
#define MAXLEN_FILENAME 60     // 文件名最大长度
#define MAXLEN_STR 127         // 传入字符串/文件路径最大长度

#define VA_MAX (1ul << 38)                                 // 最大的虚拟地址
#define MMAP_END (VA_MAX - 2 * PGSIZE - 16 * 256 * PGSIZE) // mmap_region的最大地址
#define MMAP_BEGIN (MMAP_END - 64 * 256 * PGSIZE)          // mmap_region的最小地址

#define ELF_MAXARGS        32                              // exec的最大参数数量
#define N_OPEN_FILE_PER_PROC 10                            // 单个进程最多同时打开的文件数
#define ELF_MAXARG_LEN     (PGSIZE / ELF_MAXARGS)          // exec单个参数的最大长度

#define OPEN_CREATE 0x01       // 打开文件时, 若文件不存在则创建新的
#define OPEN_READ   0x02       // 打开文件时, 要求文件可读
#define OPEN_WRITE  0x04       // 打开文件时, 要求文件可写
#define OPEN_TRUNC  0x08       // 打开时清空文件内容 (要求同时可写; 只对数据文件起作用)
#define OPEN_APPEND 0x10       // 每次写入都写在文件当时的末尾 (只对数据文件起作用)

#define LSEEK_SET     0        // file->offset = lseek_offset
#define LSEEK_ADD     1        // file->offset += lseek_offset
#define LSEEK_SUB     2        // file->offset -= lseek_offset

#define TYPE_DATA     0        // file管理无结构的流式数据
#define TYPE_DIR      1        // file管理结构化的目录数据
#define TYPE_DIVICE   2        // file对应虚拟设备(不管理数据)

#define STDIN         0        // 标准输入
#define STDOUT        1        // 标准输出
#define STDERR        2        // 标准错误输出

typedef struct dentry {
	char name[MAXLEN_FILENAME];
    uint32 inode_num;
} dentry_t;

typedef struct file_stat {
    uint16 type;        // inode_disk->type
    uint16 nlink;       // inode_disk->nlink
    uint32 size;        // inode_disk->size
    uint32 inode_num;   // inode->inode_num
    uint32 offset;      // file->offset
} file_stat_t;

typedef struct memstat {
    uint32 free_kernel_pages;   // 内核空间空闲页数
    uint32 free_user_pages;     // 用户空间空闲页数
    uint64 cow_faults;          // 累计的写时复制缺页次数
    uint64 lazy_faults;         // 累计的懒分配缺页次数
    uint32 total_kernel_pages;  // 内核空间总页数
    uint32 total_user_pages;    // 用户空间总页数
    uint32 cached_user_pages;   // 借给磁盘缓冲区的用户页数 (已计入free_user_pages)
} memstat_t;

typedef struct utsname {
    char sysname[16];           // 系统名称
    char nodename[16];          // 主机名
    char release[16];           // 版本号
    char version[32];           // 构建信息
    char machine[16];           // 硬件架构
    uint32 ncpu;                // CPU核数
} utsname_t;

typedef struct procinfo {
    int pid;                    // 0表示这个槽位空闲
    int ppid;                   // 父进程pid
    int state;                  // 1 RUNNABLE, 2 RUNNING, 3 SLEEPING, 4 ZOMBIE
    int prio;                   // 当前调度级别
    char name[16];              // 进程名
    uint64 cpu_ticks;           // 累计占用CPU的滴答数
    uint64 vsz_pages;           // 用户地址空间大小 (页数)
    int pgid;                   // 进程组号
    int tgid;                   // 所属进程的进程号 (线程的tgid是主线程的pid)
} procinfo_t;

/* 信号 (编号与Linux一致); 被信号终止的进程退出码为 128 + 信号号 */
#define SIGHUP  1               // 挂断 (shell退出后, 被停止的孤儿进程收到它)
#define SIGINT  2               // 键盘中断 (Ctrl-C)
#define SIGKILL 9               // 强制终止, 不能捕获或忽略
#define SIGUSR1 10
#define SIGUSR2 12
#define SIGTERM 15
#define SIGCONT 18              // 继续运行被停止的进程 (作业控制)
#define SIGSTOP 19              // 停止, 不能捕获或忽略
#define SIGTSTP 20              // 键盘停止 (Ctrl-Z)
#define SIGTTIN 21              // 后台进程读控制台, 默认动作是停止
#define SIGWINCH 28             // 终端窗口大小改变, 默认忽略
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)   // 默认动作 (终止)
#define SIG_IGN ((sighandler_t)1)   // 忽略
#define SIG_ERR ((sighandler_t)-1)  // signal()失败的返回值

typedef struct statfs {
    uint32 block_size;          // 块大小 (字节)
    uint32 total_blocks;        // 数据区总块数
    uint32 free_blocks;         // 空闲数据块数
    uint32 total_inodes;        // inode总数
    uint32 free_inodes;         // 空闲inode数
} statfs_t;

/* sys_fsstat返回的文件系统统计 (与内核fs/type.h中的定义相同, Astra拓展九) */
typedef struct fsstat {
    uint64 disk_reads;          // 磁盘读请求数 (块)
    uint64 disk_writes;         // 磁盘写请求数 (块, 包括日志区)
    uint64 log_writes;          // log_write调用次数
    uint64 absorbed;            // 其中已经在事务里的块 (不增加写盘)
    uint64 commits;             // 提交的事务数
    uint64 committed_blocks;    // 提交的块数之和
    uint32 replayed;            // 启动时重放的块数
    uint32 log_enabled;         // 是否使用日志
    uint32 log_size;            // 日志区域的块数
    uint32 pending;             // 当前事务中还没有提交的块数
} fsstat_t;

typedef struct schedstat {
    int pid;
    int state;          // 0 UNUSED, 1 RUNNABLE, 2 RUNNING, 3 SLEEPING, 4 ZOMBIE
    int prio;           // 当前级别 (0最高)
    int base_prio;      // 基础级别
    uint64 cpu_ticks;   // 累计占用CPU的滴答数 (1滴答约0.1秒)
    uint64 nsched;      // 被调度运行的次数
} schedstat_t;

/* 网络 (Astra拓展十五, 与内核net/type.h中的定义相同) */
#define SOCK_ICMP 1             // 收发ICMP回显报文 (ping)
#define SOCK_UDP  2
#define SOCK_TCP  3             // 建立连接之后可以用read/write操作
#define NET_MSG_MAX 1480        // 一个报文最多携带的字节数 (UDP再减去8字节的头部)

#define NET_EINVAL   -1         // 参数错误
#define NET_EAGAIN   -2         // 超时, 没有数据
#define NET_EINTR    -3         // 等待被信号打断
#define NET_EUNREACH -4         // 没有网卡, 到不了这个地址
#define NET_EMSGSIZE -5         // 一个报文放不下
#define NET_EADDRINUSE -6       // 端口已经被占用
#define NET_EREFUSED -7         // 对方的端口没有人接收
#define NET_ERESET   -8         // 连接被对方中断
#define NET_ETIMEDOUT -9        // 反复重传都没有回应
#define NET_ENOSPC   -10        // 套接字或连接用完了

#define IP4(a, b, c, d) ((uint32)(a) << 24 | (uint32)(b) << 16 | (uint32)(c) << 8 | (uint32)(d))

typedef struct netaddr {        // 整数都是主机字节序
    uint32 ip;
    uint16 port;
    uint16 ttl;                 // 收到的报文的TTL (发送时忽略)
} netaddr_t;

typedef struct netinfo {
    uint32 ip, netmask, gateway, dns;
    uint8 mac[6];
    uint8 up;                   // 有网卡
    uint8 nsock;                // 正在使用的套接字数
    uint64 rx_frames, tx_frames, rx_dropped, tx_dropped;
    struct {
        uint32 ip;
        uint8 mac[6];
        uint8 state;            // 0 空闲, 1 等待应答, 2 有效
        uint8 pad;
    } arp[8];
} netinfo_t;

/* 第一类: 系统调用函数 */

uint64 sys_brk(uint64 new_heap_top);
uint64 sys_mmap(uint64 start, uint32 len);
uint64 sys_munmap(uint64 start, uint32 len);
uint32 sys_fork();
uint32 sys_wait(uint32 *exit_state);
void   sys_exit(uint32 exit_state);
uint32 sys_sleep(uint32 ntick);
uint32 sys_getpid();
uint32 sys_exec(char *path, char **argv);
uint32 sys_open(char *path, uint32 open_mode);
uint32 sys_close(uint32 fd);
uint32 sys_read(uint32 fd, uint32 len, void *addr);
uint32 sys_write(uint32 fd, uint32 len, void *addr);
uint32 sys_lseek(uint32 fd, uint32 offset, uint32 flag);
uint32 sys_dup(uint32 fd);
uint32 sys_fstat(uint32 fd, file_stat_t *stat);
uint32 sys_get_dentries(uint32 fd, dentry_t *buf, uint32 buf_len);
uint32 sys_mkdir(char *path);
uint32 sys_chdir(char *new_path);
uint32 sys_print_cwd();
uint32 sys_link(char *old_path, char *new_path);
uint32 sys_unlink(char *path);
uint32 sys_rename(char *old_path, char *new_path);
uint32 sys_panictest(uint32 n);
uint32 sys_memstat(memstat_t *st);
uint32 sys_pipe(uint32 fds[2]);
uint32 sys_dup2(uint32 old_fd, uint32 new_fd);
int    sys_getcwd(char *buf, uint32 len);
uint32 sys_consmode(uint32 raw);
uint32 sys_schedstat(uint32 pid, schedstat_t *st);
uint32 sys_nice(uint32 level);
uint32 sys_cons_wait(uint32 ticks);
uint32 sys_uname(utsname_t *u);
uint32 sys_procinfo(uint32 slot, procinfo_t *info);
uint32 sys_statfs(statfs_t *st);
int    sys_kill(int pid, int sig);
uint64 sys_uptime();
/* 伪终端 (Astra拓展十八) */
int sys_openpty(uint32 fds[2]);          // fds[0]是主端, fds[1]是从端; 用完返回-1
int sys_ttyctl(int fd, int cmd, uint32 arg);
#define TTY_SETCTTY 1                    // fd是从端: 成为本进程的控制终端, 本进程是它的会话首进程
#define TTY_GWINSZ  2                    // 返回 行数<<16 | 列数
#define TTY_SWINSZ  3                    // arg是 行数<<16 | 列数; 前台进程组收到SIGWINCH
#define TTY_SIGNAL  4                    // fd是主端: arg为0返回终端里的进程数; SIGHUP挂断; SIGKILL强制结束

#define WAIT_NOHANG 1
#define WAIT_UNTRACED 2                                   // 也报告被停止的子进程 (作业控制)
#define WIFSTOPPED(s) (((s) & 0xffffff00u) == 0x7f000000u) // waitpid得到的状态表示"被停止"
#define WSTOPSIG(s)   ((int)((s) & 0xff))                 // 让它停止的信号
int sys_waitpid(int pid, uint32 *exit_state, uint32 options);
sighandler_t signal(int sig, sighandler_t handler);
int    sys_setpgid(int pid, int pgid);
int    sys_tcsetpgrp(int pgid);
uint32 sys_sync();
uint32 sys_fsstat(fsstat_t *st);
int    sys_crash(uint32 nwrites);
int    sys_clone(void *entry, void *arg, void *stack);
void   sys_thread_exit(int code);
int    sys_thread_join(int tid, int *code);
int    sys_gettid(void);
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
int    sys_futex(volatile int *addr, int op, int val);
int    sys_socket(uint32 type);
int    sys_sendto(int fd, void *buf, uint32 len, netaddr_t *to);
int    sys_recvfrom(int fd, void *buf, uint32 len, netaddr_t *from, uint32 timeout); // timeout: 滴答数, 0表示一直等
int    sys_netinfo(netinfo_t *info);
int    sys_bind(int fd, uint32 port);            // 返回端口号; port为0时返回自动选好的端口
int    sys_connect(int fd, netaddr_t *to, uint32 timeout);   // 以下用于TCP; timeout: 滴答数, 0表示一直等
int    sys_listen(int fd, uint32 backlog);
int    sys_accept(int fd, netaddr_t *from, uint32 timeout);  // 返回新连接的文件描述符
int    sys_shutdown(int fd);                     // 不再发送, 仍然可以接收

/* 网络用的小工具 (net.c, Astra拓展十五) */
int    ip_parse(char *s, uint32 *ip);            // "10.0.2.2" -> 整数, 成功返回1
char  *ip_str(uint32 ip, char *buf);             // 整数 -> "10.0.2.2", buf至少16字节, 返回buf
uint16 ip_checksum(void *data, uint32 len);      // 互联网校验和, 结果可以直接存进报文
int    dns_query(netaddr_t *server, char *name, uint32 *ip); // 向指定的服务器查询, 返回值同host_resolve
int    host_resolve(char *host, uint32 *ip);     // 地址或域名 -> 整数: 成功0, 域名不存在NET_EINVAL, 服务器没有应答NET_EAGAIN

/* 用户态线程库 (thread.c, Astra拓展十二) */
int thread_create(int (*fn)(void *), void *arg); // 创建线程运行fn(arg), 返回线程号, 失败返回-1
int thread_join(int tid, int *ret);              // 等待线程结束, ret得到fn的返回值; 返回tid, 失败返回-1
int thread_self(void);                           // 当前线程号

/* 互斥锁与条件变量 (基于futex); 初始化为全0即可, 例如 static mutex_t m; */
typedef struct { volatile int v; } mutex_t;      // 0: 没有上锁 1: 上锁 2: 上锁且可能有人在等
typedef struct { volatile int seq; } cond_t;     // 每次signal/broadcast加1
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);
void cond_wait(cond_t *c, mutex_t *m);           // 释放m并等待, 被唤醒后重新获得m (可能被无故唤醒, 调用者要在循环里检查条件)
void cond_signal(cond_t *c);
void cond_broadcast(cond_t *c);

/* 第二类: 其他辅助函数 */

void memset(void *begin, uint8 data, uint32 n);
int strcmp(const char *p, const char *q);
char *strcpy(char *dst, const char *src);
char *strchr(const char *s, char c);
int atoi(const char *s);
uint64 rdtime();                                     // 读取时钟计数器 (QEMU virt上频率是10MHz)
void put_col(uint32 fd, const char *s, int width);   // 输出字符串, 右侧补空格到width列 (左对齐)
void put_num(uint32 fd, int n, int width);           // 输出整数, 左侧补空格到width列 (右对齐)
void memmove(void *dst, const void *src, uint32 n);
int strncmp(const char *p, const char *q, uint32 n);
int strlen(const char *str);
uint32 stdin(char *str, uint32 len);
uint32 stdout(char *str, uint32 len);
uint32 stderr(char *str, uint32 len);
void fprintf(uint32 fd, const char *fmt, ...);
void print_fstat(file_stat_t *stat, char *filename);
void print_dentries(dentry_t* de, uint32 len, char *filename);

#endif