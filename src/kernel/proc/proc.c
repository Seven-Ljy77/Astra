#include "mod.h"

// 这个文件通过make build生成, 是proczero对应的ELF文件
#include "initcode.h"
#define initcode target_user_initcode
#define initcode_len target_user_initcode_len

// in trampoline.S
extern char trampoline[];

// in swtch.S
extern void swtch(context_t *old, context_t *new);

// in trap/trap_user.c
extern void trap_user_return();

// Lab6: 进程槽位数组，初始化与分配逻辑由 proc_init/proc_alloc 完成。
static proc_t proc_list[N_PROC];

// TODO(Lab6): 改造 proc_make_first 时，将 proczero 改为指向进程槽位的指针。
// 当前暂时保留旧的首进程对象及其初始化实现。
static proc_t proczero;

// 获得一个初始化过的用户页表
// 完成trapframe和trampoline的映射
pgtbl_t proc_pgtbl_init(uint64 trapframe)
{
    // 每个进程有自己独立的页表，例如 proczero.pgtbl
    // 这样不同进程可以访问相同的虚拟地址但是不同的物理地址
    // 这个函数只返回一个初始化后的页表首地址，不直接修改 proczero.pgtbl

    pgtbl_t pgtbl = pmem_alloc(true);

    vm_mappages(pgtbl , TRAMPOLINE , (uint64)trampoline , PGSIZE , PTE_R | PTE_X);
    vm_mappages(pgtbl , TRAPFRAME , trapframe , PGSIZE , PTE_R | PTE_W);

    return pgtbl;
}

/*
    第一个用户态进程的创建
    它的代码和数据位于initcode.h的initcode数组

    第一个进程的用户地址空间布局:
    trapoline   (1 page)
    trapframe   (1 page)
    ustack      (1 page)
    .......
                        <--heap_top
    code + data (1 page)
    empty space (1 page) 最低的4096字节 不分配物理页，同时不可访问

	注意: 用用户空间的地址映射需要标记 PTE_U
*/
void proc_make_first()
{
    // 设置 pid
    proczero.pid = 0;
    // TODO(Lab5): 初始化 proczero.mmap，保留现有进程创建逻辑。

    // 申请 trapframe 物理页并同时映射 trapframe 和 trampoline
    trapframe_t *trapframe = pmem_alloc(true);
    proczero.pgtbl = proc_pgtbl_init((uint64)trapframe);
    proczero.tf = trapframe;

    // 按要求预先分配一页用户栈，前两页分别是 trampoline 和 trapframe，因此这个用户栈用第三页
    void *ustack = pmem_alloc(false);
    vm_mappages(proczero.pgtbl , (VA_MAX - 3 * PGSIZE) , (uint64)ustack , PGSIZE , PTE_R | PTE_W | PTE_U);

    // 记录已经分配的用户栈数量
    proczero.ustack_npage = 1;

    // user.ld 指定用户程序从 0x1000 开始，这里的 0x1000 是虚拟地址
    proczero.heap_top = 0x2000;

    // 为用户代码 elf 申请一个页，并复制用户代码到这个页
    void *elf_data_pg = pmem_alloc(false);
    vm_mappages(proczero.pgtbl , 0x1000 , (uint64)elf_data_pg , PGSIZE , PTE_R | PTE_X | PTE_U);
    assert(initcode_len <= PGSIZE, "initcode too large");
    memmove(elf_data_pg , initcode , initcode_len);

    // sp 字段决定用户进程第一次运行时，从哪里开始运行，因此 sp 填用户栈的栈顶指针
    trapframe->sp = VA_MAX - 2 * PGSIZE;

    // user_to_kern_epc 字段填写用户程序入口
    trapframe->user_to_kern_epc = 0x1000;

    // KSTACK 为进程陷入内核后使用的内核内存中的栈，在本 lab4 中，多个进程共同使用同一个内核页表
    proczero.kstack = KSTACK(0); // 内核栈第一个页的虚拟地址
    proczero.ctx.sp = proczero.kstack + PGSIZE;
    proczero.ctx.ra = (uint64)trap_user_return; // 返回时执行这个函数

    mycpu()->proc = &proczero;

    // 进入 swtch 函数
    // 因为 ra 设置了 trap_user_return ，因此 swtch 结束后进入 trap_user_return 函数
    swtch(&mycpu()->ctx , &proczero.ctx);   
}
/* TODO(Lab6): 将上方单进程 proczero 改为指向 proc_list 槽位的指针；
 * 保留并改造 proc_make_first，初始化后解锁返回，不再直接 swtch。
 * 以下教师框架尚未实现，勿将旧初始化路径视为 lab6 调度实现。
 */
// 全局pid + 保护它的锁
static int global_pid;
static spinlock_t pid_lk;

/* 获取一个pid */
static int alloc_pid()
{
    int tmp = 0;
    spinlock_acquire(&pid_lk);
    assert(global_pid > 0, "alloc_pid: overflow");
    tmp = global_pid++;
    spinlock_release(&pid_lk);
    return tmp;
}

/* 释放进程锁 + trap_user_return */
static void proc_return()
{
}

/* 进程模块初始化 */
void proc_init()
{
}

/*
    申请一个UNUSED进程结构体(返回时带锁)
    并执行通用的初始化逻辑
*/
proc_t *proc_alloc()
{
}

/*
    回收一个进程结构体并释放它包含的资源
    tips: 调用者需要持有进程锁
*/
void proc_free(proc_t *p)
{
}

/*
    父进程产生子进程
    UNUSED -> RUNNABLE
*/
int proc_fork()
{
}

/*
    进程主动放弃CPU控制权
    RUNNING->RUNNABLE
*/
void proc_yield()
{
}

/*
    当父进程退出时, 让它的所有子进程认proczero为父
    因为proczero永不退出, 可以回收子进程的资源
*/
static void proc_reparent(proc_t *parent)
{
}

/*
    唤醒等待呼叫的进程
    由proc_exit调用
    tips: 调用者需要持有p的进程锁
*/
static void proc_try_wakeup(proc_t *p)
{
}

/*
    进程退出
    RUNNING -> ZOMBIE
*/
void proc_exit(int exit_code)
{
}

/*
    父进程等待一个子进程进入ZOMBIE状态
    1. 如果等到: 释放子进程, 返回子进程的pid, 将子进程的退出状态传出到user_addr
    2. 如果发现没孩子: 返回-1
    3. 如果没等到: 父进程进入睡眠状态
*/
int proc_wait(uint64 user_addr)
{
}

/*
    进程等待sleep_space对应的资源, 进入睡眠状态
    RUNNING -> SLEEPING
*/
void proc_sleep(void *sleep_space, spinlock_t *lock)
{
}

/*
    唤醒所有等待sleep_space的进程
    SLEEPING -> RUNNABLE
*/
void proc_wakeup(void *sleep_space)
{
}

/*
    用户进程切换到调度器
    tips: 调用者保证持有当前进程的锁
*/
void proc_sched()
{
}

/*
    调度器
    RUNNABLE->RUNNING
*/
void proc_scheduler()
{
}