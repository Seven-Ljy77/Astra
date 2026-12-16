/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab4 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once
#include "../arch/type.h"
#include "../lock/type.h"

// 同优先级的上下文
typedef struct context
{
    uint64 ra; // 返回地址
    uint64 sp; // 栈指针

    // callee-saved通用寄存器
    uint64 s0;
    uint64 s1;
    uint64 s2;
    uint64 s3;
    uint64 s4;
    uint64 s5;
    uint64 s6;
    uint64 s7;
    uint64 s8;
    uint64 s9;
    uint64 s10;
    uint64 s11;
} context_t;

// 浮点寄存器 (fpu.S按这个布局读写)
typedef struct fpu
{
    /*   0 */ uint64 f[32];
    /* 256 */ uint64 fcsr; // 舍入方式与异常标志
} fpu_t;

// 跨优先级的上下文
typedef struct trapframe
{
    /*   0 */ uint64 user_to_kern_satp;       // kernel page table
    /*   8 */ uint64 user_to_kern_sp;         // top of process's kernel stack
    /*  16 */ uint64 user_to_kern_trapvector; // usertrap()
    /*  24 */ uint64 user_to_kern_epc;        // saved user program counter
    /*  32 */ uint64 user_to_kern_hartid;     // saved kernel tp

    // 全部通用寄存器
    /*  40 */ uint64 ra;
    /*  48 */ uint64 sp;
    /*  56 */ uint64 gp;
    /*  64 */ uint64 tp;
    /*  72 */ uint64 t0;
    /*  80 */ uint64 t1;
    /*  88 */ uint64 t2;
    /*  96 */ uint64 s0;
    /* 104 */ uint64 s1;
    /* 112 */ uint64 a0;
    /* 120 */ uint64 a1;
    /* 128 */ uint64 a2;
    /* 136 */ uint64 a3;
    /* 144 */ uint64 a4;
    /* 152 */ uint64 a5;
    /* 160 */ uint64 a6;
    /* 168 */ uint64 a7;
    /* 176 */ uint64 s2;
    /* 184 */ uint64 s3;
    /* 192 */ uint64 s4;
    /* 200 */ uint64 s5;
    /* 208 */ uint64 s6;
    /* 216 */ uint64 s7;
    /* 224 */ uint64 s8;
    /* 232 */ uint64 s9;
    /* 240 */ uint64 s10;
    /* 248 */ uint64 s11;
    /* 256 */ uint64 t3;
    /* 264 */ uint64 t4;
    /* 272 */ uint64 t5;
    /* 280 */ uint64 t6;
} trapframe_t;

// 外部结构体
typedef uint64 *pgtbl_t;
typedef struct mmap_region mmap_region_t;
typedef struct inode inode_t;
typedef struct file file_t;

/*
    可能的进程状态转换：
    UNUSED -> RUNNABLE 进程初始化
    RUNNABLE -> RUNNIGN 进程获得CPU使用权
    RUNNING -> RUNNABLE 进程失去CPU使用权
    RUNNING -> SLEEPING 进程睡眠
    SLEEPING -> RUNNABLE 进程苏醒
    RUNNING -> ZOMBIE 进程宣布退出
    ZOMBIE -> UNUSED 进程被父进程回收
    RUNNING -> STOPPED 收到停止信号(SIGSTOP/SIGTSTP/SIGTTIN), 作业控制 (Astra拓展十一)
    STOPPED -> RUNNABLE 收到SIGCONT或SIGKILL
*/
enum proc_state
{
    UNUSED,   // 未被使用
    RUNNABLE, // 准备就绪
    RUNNING,  // 运行中
    SLEEPING, // 睡眠等待
    ZOMBIE,   // 濒临死亡
    STOPPED,  // 被停止信号暂停, 等待SIGCONT (作业控制, Astra拓展十一; 放在最后, 前面各状态的编号不变)
};

// MLFQ就绪队列的级别数 (0最高), 以及进入就绪队列的原因
#define NLEVEL 4
#define SCHED_NEW 0    // 新创建的进程
#define SCHED_WAKEUP 1 // 睡眠后被唤醒
#define SCHED_YIELD 2  // 被抢占或者用完时间片

// sys_schedstat返回的调度统计信息 (用户态help.h中有同样的定义)
typedef struct schedstat {
    int pid;
    int state;          // enum proc_state
    int prio;           // 当前级别
    int base_prio;      // 基础级别
    uint64 cpu_ticks;   // 累计占用CPU的滴答数
    uint64 nsched;      // 被调度运行的次数
} schedstat_t;

// sys_procinfo返回的进程信息 (用户态help.h中有同样的定义)
typedef struct procinfo {
    int pid;                    // 0表示这个槽位空闲
    int ppid;                   // 父进程pid
    int state;                  // enum proc_state
    int prio;                   // 当前调度级别
    char name[16];              // 进程名 (exec的程序名)
    uint64 cpu_ticks;           // 累计占用CPU的滴答数
    uint64 vsz_pages;           // 用户地址空间大小 (页数, 包括还没有分配的懒分配页)
    int pgid;                   // 进程组号
    int tgid;                   // 所属进程的进程号 (组长的pid; 主线程tgid == pid, Astra拓展十二)
} procinfo_t;

/*
    信号 (Astra拓展, 见proc/signal.c)
    编号与Linux一致; 默认动作: SIGCONT是继续, 四个停止信号是停止 (作业控制, Astra拓展十一), 其余都是终止进程,
    退出码为 128 + 信号号
*/
#define NSIG    32
#define SIGHUP  1   // 挂断: 父进程退出后, 被停止的孤儿进程收到它和SIGCONT
#define SIGINT  2   // 键盘中断 (Ctrl-C)
#define SIGKILL 9   // 强制终止: 不能捕获、忽略或屏蔽
#define SIGUSR1 10  // 用户自定义
#define SIGUSR2 12  // 用户自定义
#define SIGTERM 15  // 请求终止
#define SIGCONT 18  // 继续运行被停止的进程 (默认动作: 继续)
#define SIGSTOP 19  // 停止: 不能捕获、忽略或屏蔽
#define SIGTSTP 20  // 键盘停止 (Ctrl-Z)
#define SIGTTIN 21  // 后台进程读控制台
#define SIGWINCH 28 // 终端窗口大小改变 (默认忽略)

#define SIG_STOP_MASK (SIG_BIT(SIGSTOP) | SIG_BIT(SIGTSTP) | SIG_BIT(SIGTTIN))

// waitpid报告"子进程被停止"时写给用户的状态 (正常退出码不会是这种形式)
#define WAIT_STOPPED_STATUS(sig) (0x7f000000 | (sig))

#define SIG_DFL 0   // 默认动作
#define SIG_IGN 1   // 忽略

#define SIG_BIT(sig) (1u << (sig))

/*
    投递信号时压入用户栈的现场 (sigframe)
    保存的是trapframe中用户可见的部分: ra ~ t6 共31个寄存器和pc, 以及进入处理函数之前的屏蔽位图
    sigreturn时原样恢复; trapframe中给内核用的字段(页表、内核栈等)不保存, 用户无法借此篡改
*/
#define SIGFRAME_NREG 31
typedef struct sigframe {
    uint64 regs[SIGFRAME_NREG]; // trapframe中从ra到t6的寄存器
    uint64 epc;                 // 被打断的用户pc
    uint32 blocked;             // 原来的屏蔽位图
    uint32 sig;                 // 信号号 (调试用)
    fpu_t fpu;                  // 被打断时的浮点寄存器
} sigframe_t;

// 用户地址空间 (定义在mem/type.h; 这里的头文件包含顺序不一定先看到它, 先声明)
typedef struct mm mm_t;

// 单个进程最多打开N_OPEN_FILE_PER_PROC个文件
#define N_OPEN_FILE_PER_PROC 10

/*
    打开文件表与工作目录 (Astra拓展十二: 多线程)
    同一进程的线程共用一个files_t (引用计数); fork时子进程新建一个, 复制父进程的表
    lk保护open_file数组的修改 (分配fd、close、dup2) 和cwd的替换
*/
typedef struct files
{
    spinlock_t lk;
    int ref;                                 // 使用它的线程数, 为0表示空闲
    inode_t *cwd;                            // 工作目录
    file_t *open_file[N_OPEN_FILE_PER_PROC]; // 打开文件表: fd -> file
} files_t;

#define PROC_NAME_LEN 16

// 进程
typedef struct proc
{
    int pid;                  // 标识符
    char name[PROC_NAME_LEN]; // 进程名称

    spinlock_t lk;         // 自旋锁, 保护下面4个字段
    enum proc_state state; // 进程状态
    struct proc *parent;   // 父进程
    int exit_code;         // 进程退出状态(父进程关心)
    void *sleep_space;     // 进程睡眠位置(等待的资源)

    // 信号 (Astra拓展, 见proc/signal.c), 由lk保护
    uint32 sig_pending;          // 待处理的信号 (位图, 第sig位)
    uint32 sig_blocked;          // 屏蔽的信号: 执行某信号的处理函数期间屏蔽它自己, 防止嵌套
    uint64 sig_handler[NSIG];    // SIG_DFL / SIG_IGN / 用户处理函数地址
    uint64 sig_restorer;         // 处理函数返回后跳到的用户态桩代码(__sigreturn)的地址
    int pgid;                    // 进程组号 (fork继承; Ctrl-C发给控制台前台进程组的全部进程)
    int ctty;                    // 控制终端: 0是串口控制台, 其他是伪终端 (fork继承, Astra拓展十八)
    uint32 ctty_gen;             // 那个伪终端的代数: 终端释放后被别人重新使用时对不上, 视为已经挂断
    int stop_sig;                // 作业控制: 让它停止的信号
    bool stop_reported;          // 作业控制: 这次停止已经通过waitpid报告给父进程了
    bool cont_seen;              // 作业控制: 取出停止信号之后又收到了SIGCONT, 不必再停 (见proc_stop)

    // 被信号打断的系统调用的重新执行 (作业控制, Astra拓展十一; 进程私有, 不需要锁)
    uint64 sys_a0;               // 系统调用的第一个参数 (返回值会覆盖a0, 重新执行时要恢复)
    bool sys_intr;               // 这次系统调用中, 某个可中断的等待因为信号而提前放弃了 (还没有做任何事)
    bool sys_restart;            // 上一次系统调用可以在进程继续运行后重新执行
    struct file *sys_file;       // 这次系统调用通过arg_fd取到的文件, 持有一个引用, 系统调用结束时放开 (Astra拓展十二)

    /*
        线程 (Astra拓展十二, 见proc/thread.c): 同一进程的线程组成线程组, 组长是主线程, 进程号就是组长的pid
        pid是每个线程自己的编号(tid); 其他线程的parent为NULL (父子关系只记在组长上, waitpid自然跳过线程)
        下面两个字段只在组长上有意义, 由组长的lk保护
    */
    struct proc *leader;         // 组长; 主线程指向自己
    int nlive;                   // 还没有退出的线程数 (组长)
    bool group_exiting;          // 进程正在退出 (exit或致命信号), 其他线程收到SIGKILL (组长)
    bool group_stop;             // 这个停止信号是线程组里别的线程转发来的, 不再转发 (见signal_deliver)
    uint64 futex_addr;           // 在futex上等待时: 等待的用户地址 (由futex_lk保护, 见proc/thread.c)

    mm_t *mm;            // 用户地址空间: 页表、堆、栈、mmap (同一进程的线程共用, Astra拓展十二, 见mem/mm.c)
    trapframe_t *tf;     // 用户态内核态切换时的运行环境暂存空间 (每个线程一个)
    uint64 tf_va;        // tf在用户页表中的虚拟地址 (这个线程的trapframe槽位)

    uint64 kstack; // 内核栈的虚拟地址
    context_t ctx; // 内核态进程上下文

    // 浮点现场 (进程私有, 不需要锁, 见proc.c中的fpu_save / fpu_restore)
    fpu_t fpu;        // 不在CPU上时的浮点寄存器
    bool fpu_in_mem;  // fpu是最新的, CPU上的浮点寄存器不属于这个进程: 返回用户态之前要装入

    // 调度信息 (MLFQ, 由sched.c中的sched_lk保护, 见proc/sched.c)
    struct proc *qnext; // 就绪队列中的下一个进程
    int prio;           // 当前所在的级别 (0最高)
    int base_prio;      // 基础级别 (nice设置, 被提升时回到这里, fork继承)
    int64 slice_left;   // 当前级别剩余的时间片 (time计数器的周期数, 按实际运行时间扣除)
    bool slice_expired; // 正要因为时间片用完而让出CPU (排队尾); 为假则是被抢占 (排队头)
    uint64 run_start;   // 这一次开始运行(或上一次记账)时time计数器的值
    uint64 cpu_time;    // 累计占用CPU的时间 (time计数器的周期数; 对外报告时换算成滴答)
    uint64 nsched;      // 被调度运行的次数

    int fs_op_depth;                         // 文件系统操作(begin_op)的嵌套深度 (Astra拓展九, 见fs/log.c)

    files_t *files;                          // 打开文件表与工作目录 (同一进程的线程共用)
} proc_t;

// 系统中最多同时存在N_PROC个进程
#define N_PROC 32


// 关于elf文件的解析 (来源: ECNU-OSLAB-2026 lab9框架)

/*
    ELF文件的构成:
    elf header            全局元数据
    program header table  描述各个segments
    sections(segments)    从编译和执行两个角度
    section header table  描述各个sections
*/

#define ELF_MAGIC 0x464C457FU  // "\x7FELF" in little endian

typedef struct elf_header
{
    uint32 magic;          // 应该是ELF_MAGIC
    uint8  elf[12];        // 一些信息
    uint16 type;           // ELF文件类型(如可执行文件、共享库等)
    uint16 machine;        // 机器的指令集架构(如x86、risc-v等)
    uint32 version;        // ELF版本号
    uint64 entry;          // 程序入口地址
    uint64 ph_off;         // program header table偏移量
    uint64 sh_off;         // section header table偏移量
    uint32 flags;          // 处理器特定标志
    uint16 eh_size;        // elf_header本身的大小
    uint16 ph_ent_size;    // program header table里每个entry的大小
    uint16 ph_ent_num;     // program header table里的entry数量
    uint16 sh_ent_size;    // section header table里每个entry的大小
    uint16 sh_ent_num;     // section header table里的entry数量
    uint16 sh_str_ndx;     // section header table中包含节字符串表索引的entry的索引
} elf_header_t;

// program header
typedef struct program_header
{
    uint32 type;
    uint32 flags;
    uint64 off;
    uint64 va;
    uint64 pa;
    uint64 file_size;
    uint64 mem_size;
    uint64 align;
} program_header_t;

// program_header->type = load 时载入内存
#define ELF_PROG_LOAD        1

// program_header->flags取值
#define ELF_PROG_FLAG_EXEC   1
#define ELF_PROG_FLAG_WRITE  2
#define ELF_PROG_FLAG_READ   4

// 最大参数量
#define ELF_MAXARGS          32
// 单个参数长度限制
#define ELF_MAXARG_LEN       (PGSIZE / ELF_MAXARGS)
