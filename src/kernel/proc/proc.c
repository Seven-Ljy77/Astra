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
static proc_t *proczero;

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
    proczero = proc_alloc();
    assert(proczero != NULL , "proczero init failed");

    // proczero 的特有初始化
    void *ustack = pmem_alloc(false);
    vm_mappages(proczero->pgtbl , (VA_MAX - 3 * PGSIZE) , (uint64)ustack , PGSIZE , PTE_R | PTE_W | PTE_U);
    proczero->ustack_npage = 1;
    proczero->heap_top = 0x2000;
    void *elf_data_pg = pmem_alloc(false);
    vm_mappages(proczero->pgtbl , 0x1000 , (uint64)elf_data_pg , PGSIZE , PTE_R | PTE_X | PTE_U);
    assert(initcode_len <= PGSIZE, "initcode too large");
    memmove(elf_data_pg , initcode , initcode_len);
    proczero->tf->sp = VA_MAX - 2 * PGSIZE;
    proczero->tf->user_to_kern_epc = 0x1000;

    proczero->state = RUNNABLE;
    spinlock_release(&proczero->lk);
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
    proc_t *p = myproc();
    assert(p != NULL, "proc_return: no current process");
    assert(spinlock_holding(&p->lk), "proc_return: proc lock not held");

    spinlock_release(&p->lk);
    trap_user_return();
}

/* 进程模块初始化 */
void proc_init()
{
    global_pid = 1;
    spinlock_init(&pid_lk , (char *)"pid_lk");

    for (int i=0 ; i < N_PROC ; i++) {
        proc_t *p = &proc_list[i];
        
        spinlock_init(&(p->lk) , (char *)"proc_lk");
        p->state = UNUSED;
        p->parent = NULL;
        p->exit_code = 0;
        p->sleep_space = NULL;
    }
}

/*
    申请一个UNUSED进程结构体(返回时带锁)
    并执行通用的初始化逻辑
*/
proc_t *proc_alloc()
{
    for (int i=0 ; i < N_PROC ; i++) {
        proc_t *p = &proc_list[i];

        spinlock_acquire(&p->lk);
        if (p->state != UNUSED) {
            spinlock_release(&p->lk);
            continue;
        }
        
        // 找到一个 UNUSED
        p->name[0] = '\0';
        p->pid = alloc_pid();
        p->state = UNUSED;
        p->parent = NULL;
        p->exit_code = 0;
        p->sleep_space = NULL;

        p->tf = pmem_alloc(true);
        p->pgtbl = proc_pgtbl_init((uint64)p->tf);
        p->heap_top = 0;
        p->ustack_npage = 0;
        p->mmap = NULL;
        p->kstack = KSTACK(i);
        memset(&p->ctx, 0, sizeof(p->ctx));
        p->ctx.sp = p->kstack + PGSIZE;
        p->ctx.ra = (uint64)proc_return;

        return p;
    }

    return NULL;
}

/*
    回收一个进程结构体并释放它包含的资源
    tips: 调用者需要持有进程锁
*/
void proc_free(proc_t *p)
{
    uvm_destroy_pgtbl(p->pgtbl);
    p->pgtbl = NULL;
    pmem_free((uint64)p->tf , true);
    p->tf = NULL;

    mmap_region_t *ptr = p->mmap;
    while (ptr != NULL) {
        mmap_region_t *next = ptr->next;
        mmap_region_free(ptr);
        ptr = next;
    }
    p->mmap = NULL;

    p->pid = 0;
    p->name[0] = '\0';
    p->heap_top = 0;
    p->ustack_npage = 0;
    p->parent = NULL;
    p->exit_code = 0;
    p->sleep_space = NULL;
    memset(&p->ctx, 0, sizeof(p->ctx));
    p->state = UNUSED;
}

/*
    父进程产生子进程
    UNUSED -> RUNNABLE
*/
int proc_fork()
{
    proc_t *parent = myproc();
    assert(parent != NULL, "proc_fork: no current process");

    proc_t *child = proc_alloc();
    if (child == NULL)
        return -1;

    uvm_copy_pgtbl(parent->pgtbl, child->pgtbl, parent->heap_top,
                   parent->ustack_npage, parent->mmap);
    child->heap_top = parent->heap_top;
    child->ustack_npage = parent->ustack_npage;
    memmove(child->name, parent->name, sizeof(child->name));

    mmap_region_t **list = &child->mmap;
    for (mmap_region_t *src = parent->mmap; src != NULL; src = src->next) {
        mmap_region_t *node = mmap_region_alloc();
        node->begin = src->begin;
        node->npages = src->npages;
        node->next = NULL;
        *list = node;
        list = &(node->next);
    }

    memmove(child->tf, parent->tf, sizeof(*child->tf));
    child->tf->a0 = 0;
    
    child->tf->user_to_kern_epc += 4;

    child->parent = parent;
    int pid = child->pid;
    child->state = RUNNABLE;

    // proc_alloc 会带锁返回，需要手动释放
    spinlock_release(&child->lk);
    return pid;
}

/*
    进程主动放弃CPU控制权
    RUNNING->RUNNABLE
*/
void proc_yield()
{
    proc_t *p = myproc();

    spinlock_acquire(&p->lk);
    assert(p->state == RUNNING, "proc_yield: process not running");
    p->state = RUNNABLE;
    proc_sched();

    spinlock_release(&p->lk);
}

/*
    当父进程退出时, 让它的所有子进程认proczero为父
    因为proczero永不退出, 可以回收子进程的资源
*/
static void proc_reparent(proc_t *parent) // 传入父指针
{
    spinlock_acquire(&proczero->lk);
    for (int i = 0 ; i < N_PROC ; i++) {
        proc_t *p = &proc_list[i];
        if (p->parent != parent)
            continue;
        
        spinlock_acquire(&p->lk);
        p->parent = proczero;
        if (p->state == ZOMBIE)
            proc_try_wakeup(proczero);
        spinlock_release(&p->lk);
    }
    spinlock_release(&proczero->lk);
}

/*
    唤醒等待呼叫的进程
    由proc_exit调用
    tips: 调用者需要持有p的进程锁
*/
static void proc_try_wakeup(proc_t *p)
{
    if (p->state == SLEEPING && p->sleep_space == p)
        p->state = RUNNABLE;
}

/*
    进程退出
    RUNNING -> ZOMBIE
*/
void proc_exit(int exit_code)
{
    proc_t *p = myproc();
    proc_reparent(p);

    // 读取父指针时持孩子锁，但必须在取得父锁前放开孩子锁。
    for (;;) {
        spinlock_acquire(&p->lk);
        proc_t *parent = p->parent;
        spinlock_release(&p->lk);

        spinlock_acquire(&parent->lk);
        spinlock_acquire(&p->lk);

        if (p->parent != parent) {
            // 等锁期间可能被过继，按新的父子关系重试。
            spinlock_release(&p->lk);
            spinlock_release(&parent->lk);
            continue;
        }

        p->exit_code = exit_code;
        p->state = ZOMBIE;

        proc_try_wakeup(parent);
        spinlock_release(&parent->lk);
        
        proc_sched();
    }
}

/*
    父进程等待一个子进程进入ZOMBIE状态
    1. 如果等到: 释放子进程, 返回子进程的pid, 将子进程的退出状态传出到user_addr
    2. 如果发现没孩子: 返回-1
    3. 如果没等到: 父进程进入睡眠状态
*/
int proc_wait(uint64 user_addr)
{
    proc_t *parent = myproc();

    spinlock_acquire(&parent->lk);
    while (1) {
        bool have_child = false;

        for (int i = 0; i < N_PROC; i++) {
            proc_t *child = &proc_list[i];
            if (child->parent != parent)
                continue;
            
            spinlock_acquire(&child->lk);
            have_child = true;
            if (child->state == ZOMBIE) {
                int pid = child->pid;
                if (user_addr != 0) {
                    // 现有 copyout 遇非法地址会 assert，先检查完整目标范围。
                    bool valid = user_addr < VA_MAX &&
                                 sizeof(child->exit_code) < VA_MAX - user_addr;
                    if (valid) {
                        for (uint64 j = 0; j < sizeof(child->exit_code); j++) {
                            pte_t *pte = vm_getpte(parent->pgtbl, user_addr + j, false);
                            if (pte == NULL ||
                                (*pte & (PTE_V | PTE_U | PTE_W)) !=
                                (PTE_V | PTE_U | PTE_W)) {
                                valid = false;
                                break;
                            }
                        }
                    }
                    if (!valid) {
                        spinlock_release(&child->lk);
                        spinlock_release(&parent->lk);
                        return -1;
                    }
                    uvm_copyout(parent->pgtbl, user_addr,
                                (uint64)&child->exit_code, sizeof(child->exit_code));
                }
                proc_free(child);
                spinlock_release(&child->lk);
                spinlock_release(&parent->lk);
                return pid;
            }
            spinlock_release(&child->lk);
        }
        if (!have_child) {
            spinlock_release(&parent->lk);
            return -1;
        }

        proc_sleep(parent , &parent->lk);
    }
}

/*
    进程等待sleep_space对应的资源, 进入睡眠状态
    RUNNING -> SLEEPING
*/
void proc_sleep(void *sleep_space, spinlock_t *lock)
{
    proc_t *p = myproc();

    if (lock != &p->lk) {
        spinlock_acquire(&p->lk);
        spinlock_release(lock);
    }

    p->sleep_space = sleep_space;
    p->state = SLEEPING;
    proc_sched();

    p->sleep_space = NULL;
    if (lock != &p->lk) {
        spinlock_release(&p->lk);
        spinlock_acquire(lock);
    }
}

/*
    唤醒所有等待sleep_space的进程
    SLEEPING -> RUNNABLE
*/
void proc_wakeup(void *sleep_space)
{
    for (int i = 0 ; i < N_PROC ; i++) {
        proc_t *p = &proc_list[i];
        if (p == myproc())
            continue;

        spinlock_acquire(&p->lk);

        if (p->state == SLEEPING && p->sleep_space == sleep_space)
            p->state = RUNNABLE;

        spinlock_release(&p->lk);
    }
}

/*
    用户进程切换到调度器
    tips: 调用者保证持有当前进程的锁
*/
void proc_sched()
{
    assert(!intr_get(), "proc_sched: interrupts enabled");
    cpu_t *cpu = mycpu();
    proc_t *p = myproc();

    // 检查
    assert(p != NULL, "proc_sched: no current process");
    assert(spinlock_holding(&p->lk), "proc_sched: proc lock not held");
    assert(cpu->noff == 1, "proc_sched: invalid interrupt nesting");
    assert(p->state != RUNNING, "proc_sched: still running");

    int origin = cpu->origin;
    
    // 切换为调度器进程
    swtch(&p->ctx, &cpu->ctx);

    mycpu()->origin = origin;
}

/*
    调度器
    RUNNABLE->RUNNING
*/
void proc_scheduler()
{
    cpu_t *cpu = mycpu();
    cpu->proc = NULL;

    while (1) {
        intr_on();

        for (int i = 0 ; i < N_PROC ; i++) {
            proc_t *p = &proc_list[i];

            spinlock_acquire(&p->lk);
            if (p->state != RUNNABLE) {
                spinlock_release(&p->lk);
                continue;
            }

            p->state = RUNNING;
            cpu->proc = p;
            swtch(&cpu->ctx, &p->ctx);

            cpu->proc = NULL;
            spinlock_release(&p->lk);
        }
    }
}