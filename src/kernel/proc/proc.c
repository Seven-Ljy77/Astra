/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab4 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 这个文件通过make build生成, 是proczero对应的ELF文件
#include "initcode.h"
#define initcode target_user_initcode
#define initcode_len target_user_initcode_len

// in trampoline.S
extern char trampoline[];

// in swtch.S
extern void swtch(context_t *old, context_t *new);

// in fpu.S
extern void fpu_store(fpu_t *f);
extern void fpu_load(const fpu_t *f);

// in trap/trap_user.c
extern void trap_user_return();

proc_t proc_list[N_PROC]; // sched.c也要遍历它

static bool group_all_zombie(proc_t *leader);
static void group_free_threads(proc_t *leader);
static proc_t *proczero;

/*
    浮点现场
    内核自己不使用浮点, 所以陷入内核时不必保存, 寄存器里一直是当前进程的值;
    只有换一个进程运行 (proc_sched), 或者内核要读写它 (fork、信号) 时才存到p->fpu。
    sstatus.FS让硬件告诉我们寄存器是否被改过: 返回用户态时设为Clean, 用户写了浮点寄存器就变成Dirty。
    不使用浮点的进程因此没有保存的开销。
    离开过CPU的进程fpu_in_mem为真: 它可能换到另一个核, 这个核的寄存器也可能被别的进程用过,
    下一次返回用户态时重新装入 (trap_user_return)。
*/
void fpu_save(proc_t *p)
{
    if (!p->fpu_in_mem && (r_sstatus() & SSTATUS_FS) == SSTATUS_FS_DIRTY) {
        fpu_store(&p->fpu);
        w_sstatus((r_sstatus() & ~SSTATUS_FS) | SSTATUS_FS_CLEAN);
    }
}

void fpu_restore(proc_t *p)
{
    /* 先打开浮点单元, 装入之后再设回Clean (装入本身会让它变成Dirty) */
    if (p->fpu_in_mem) {
        w_sstatus((r_sstatus() & ~SSTATUS_FS) | SSTATUS_FS_CLEAN);
        fpu_load(&p->fpu);
        p->fpu_in_mem = false;
        w_sstatus((r_sstatus() & ~SSTATUS_FS) | SSTATUS_FS_CLEAN);
    }
}

void fpu_reset(proc_t *p)
{
    memset(&p->fpu, 0, sizeof(p->fpu));
    p->fpu_in_mem = true;
}

/*
    打开文件表 files_t 的分配与引用计数 (Astra拓展十二)
    同一进程的线程共用一个files_t; 最后一个线程离开时关闭全部文件、放弃工作目录
*/
static files_t files_pool[N_PROC];
static spinlock_t files_lk; // 保护所有files_t的ref

static files_t *files_alloc(void)
{
    files_t *f = NULL;
    spinlock_acquire(&files_lk);
    for (int i = 0; i < N_PROC; i++)
        if (files_pool[i].ref == 0) {
            f = &files_pool[i];
            f->ref = 1;
            break;
        }
    spinlock_release(&files_lk);
    if (f != NULL) {
        spinlock_init(&f->lk, "files");
        f->cwd = NULL;
        for (int i = 0; i < N_OPEN_FILE_PER_PROC; i++)
            f->open_file[i] = NULL;
    }
    return f;
}

/* 当前线程工作目录的一个引用 (用完inode_put); 没有工作目录返回NULL。另一个线程可能同时chdir, 所以在锁内取引用 */
inode_t *proc_cwd_get(void)
{
    proc_t *p = myproc();
    if (p == NULL || p->files == NULL)
        return NULL;
    spinlock_acquire(&p->files->lk);
    inode_t *ip = p->files->cwd != NULL ? inode_dup(p->files->cwd) : NULL;
    spinlock_release(&p->files->lk);
    return ip;
}

void files_get(files_t *f)
{
    spinlock_acquire(&files_lk);
    f->ref++;
    spinlock_release(&files_lk);
}

/*
    一个线程不再使用f; 最后一个使用者负责关闭文件
    关闭文件可能删除文件(写磁盘、睡眠), 所以不能持有自旋锁调用, 并且放在一个文件系统操作里 (见fs/log.c)
*/
void files_put(files_t *f)
{
    spinlock_acquire(&files_lk);
    int left = --f->ref;
    if (left == 0)
        f->ref = -1; /* 正在关闭: 还不能被files_alloc拿走 */
    spinlock_release(&files_lk);
    if (left > 0)
        return;

    begin_op();
    for (int i = 0; i < N_OPEN_FILE_PER_PROC; i++) {
        if (f->open_file[i] != NULL) {
            file_close(f->open_file[i]);
            f->open_file[i] = NULL;
        }
    }
    if (f->cwd != NULL) {
        inode_put(f->cwd);
        f->cwd = NULL;
    }
    end_op();

    spinlock_acquire(&files_lk);
    f->ref = 0;
    spinlock_release(&files_lk);
}

/*
    第一个用户态进程的创建
    它的代码和数据位于initcode.h的initcode数组

    第一个进程的用户地址空间布局:
    trapoline   (1 page)
    trapframe   (MAX_THREADS pages, 槽位0是它的trapframe)
    ustack      (1 page, 栈顶USTACK_TOP)
    .......
                        <--heap_top
    code + data (1 page)
    empty space (1 page) 最低的4096字节 不分配物理页，同时不可访问

	注意: 用用户空间的地址映射需要标记 PTE_U
*/
void proc_make_first()
{
    proczero = proc_alloc(NULL);
    assert(proczero != NULL , "proczero init failed");
    proczero->files = files_alloc();
    assert(proczero->files != NULL , "proczero init failed");

    // proczero 的特有初始化
    // 启动时内存一定够用, 失败就是配置错误
    void *ustack = pmem_alloc(false);
    int ret = vm_mappages(proczero->mm->pgtbl , USTACK_TOP - PGSIZE , (uint64)ustack , PGSIZE , PTE_R | PTE_W | PTE_U);
    assert(ret == 0, "proc_make_first: out of memory");
    proczero->mm->ustack_npage = 1;
    proczero->mm->heap_top = 0x2000;
    proczero->mm->heap_base = 0x2000;
    void *elf_data_pg = pmem_alloc(false);
    ret = vm_mappages(proczero->mm->pgtbl , 0x1000 , (uint64)elf_data_pg , PGSIZE , PTE_R | PTE_X | PTE_U);
    assert(ret == 0, "proc_make_first: out of memory");
    assert(initcode_len <= PGSIZE, "initcode too large");
    memmove(elf_data_pg , initcode , initcode_len);
    icache_code_written(NULL);
    proczero->tf->sp = USTACK_TOP;
    proczero->tf->user_to_kern_epc = 0x1000;

    proczero->pgid = proczero->pid; // 自成一组, 之后的进程fork时继承

    proczero->state = RUNNABLE;
    sched_make_runnable(proczero, SCHED_NEW);
    spinlock_release(&proczero->lk);
}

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

    // 文件系统初始化需要读磁盘(会睡眠), 只能在进程上下文中进行
    // proczero是第一个进入这里的进程, 此时系统中没有其他进程, 因此不存在竞争
    static bool fs_inited = false;
    if (!fs_inited) {
        fs_inited = true;
        fs_init();

#ifndef LAB_SELFTEST // lab7/lab8的测试需要保持磁盘布局不变, 不创建/dev, 也就没有标准文件
        // proczero的标准输入/输出/错误输出依次占用fd 0/1/2, 工作目录是根目录
        // 之后创建的进程都通过fork继承它们
        begin_op();
        p->files->open_file[0] = file_open("/dev/stdin", FILE_OPEN_READ);
        p->files->open_file[1] = file_open("/dev/stdout", FILE_OPEN_WRITE);
        p->files->open_file[2] = file_open("/dev/stderr", FILE_OPEN_WRITE);
        assert(p->files->open_file[0] != NULL && p->files->open_file[1] != NULL && p->files->open_file[2] != NULL,
               "proc_return: open std files fail");
        p->files->cwd = inode_get(ROOT_INODE);
        end_op();
#endif
    }

    trap_user_return();
}

/* 进程模块初始化 */
void proc_init()
{
    global_pid = 1;
    spinlock_init(&pid_lk , (char *)"pid_lk");
    spinlock_init(&files_lk , (char *)"files_lk");
    futex_init();
    sched_init();

    for (int i=0 ; i < N_PROC ; i++) {
        proc_t *p = &proc_list[i];
        
        spinlock_init(&(p->lk) , (char *)"proc_lk");
        p->state = UNUSED;
        p->parent = NULL;
        p->exit_code = 0;
        p->sleep_space = NULL;
        p->files = NULL;
        p->mm = NULL;
        p->fs_op_depth = 0;
    }
}

/*
    申请一个UNUSED进程结构体(返回时带锁)
    并执行通用的初始化逻辑
    share_mm为NULL时新建一个空的地址空间, 否则和它共用 (创建线程, Astra拓展十二)
    返回时files为NULL, 由调用者设置 (fork新建并复制, 创建线程时共用)
*/
proc_t *proc_alloc(mm_t *share_mm)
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
        p->sig_pending = 0;
        p->sig_blocked = 0;
        for (int s = 0; s < NSIG; s++)
            p->sig_handler[s] = SIG_DFL;
        p->sig_restorer = 0;
        p->pgid = 0;
        p->ctty = 0;
        p->ctty_gen = 0;
        p->stop_sig = 0;
        p->stop_reported = false;
        p->cont_seen = false;
        p->sys_intr = p->sys_restart = false;
        p->qnext = NULL;
        p->prio = p->base_prio = 0;
        p->slice_left = 0;
        p->slice_expired = false;
        p->cpu_time = 0;
        p->run_start = 0;
        p->nsched = 0;

        // 内核页耗尽时不panic: 放回这个槽位, 返回NULL (fork失败) (Astra拓展十)
        p->tf = pmem_alloc_reserve(true, 0);
        if (share_mm != NULL)
            mm_get(share_mm);
        p->mm = p->tf == NULL ? NULL : share_mm != NULL ? share_mm : mm_alloc();
        p->tf_va = p->mm != NULL ? mm_map_tf(p->mm, p->tf) : 0;
        if (p->tf_va == 0) {
            if (p->mm != NULL)
                mm_put(p->mm);
            else if (share_mm != NULL)
                mm_put(share_mm);
            if (p->tf != NULL)
                pmem_free((uint64)p->tf, true);
            p->tf = NULL;
            p->mm = NULL;
            p->pid = 0;
            spinlock_release(&p->lk);
            return NULL;
        }
        p->files = NULL;
        p->leader = p; // 默认自成一个线程组 (fork、第一个进程); 创建线程时由proc_clone改成创建者的组长
        p->nlive = 1;
        p->group_exiting = false;
        p->futex_addr = 0;
        p->group_stop = false;
        p->sys_file = NULL;
        p->kstack = KSTACK(i);
        memset(&p->ctx, 0, sizeof(p->ctx));
        p->ctx.sp = p->kstack + KSTACK_SIZE;
        p->ctx.ra = (uint64)proc_return;
        fpu_reset(p);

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
    // 撤销这个线程的trapframe槽位; 最后一个使用地址空间的线程销毁页表和mmap链表
    mm_unmap_tf(p->mm, p->tf_va);
    mm_put(p->mm);
    p->mm = NULL;
    p->tf_va = 0;
    pmem_free((uint64)p->tf , true);
    p->tf = NULL;

    // 打开的文件和工作目录已经在proc_exit中放弃了(关闭文件可能要读写磁盘而睡眠, 不能持自旋锁做)
    assert(p->files == NULL, "proc_free: files not released");

    p->pid = 0;
    p->name[0] = '\0';
    p->leader = NULL;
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

    proc_t *child = proc_alloc(NULL);
    if (child == NULL)
        return -1;

    // 写时复制: 只复制页表, 不复制数据页面; 页表需要的内核页不够时fork失败
    /*
        多线程 (Astra拓展十二): 复制期间父进程的其他线程不能修改地址空间; 复制把父进程可写的页面改成只读的
        写时复制页, 其他核上的线程可能还缓存着可写的TLB项, 必须让它们刷新, 否则它们的写入会被子进程看到
    */
    spinlock_acquire(&parent->mm->lk);
    int copy_ret = uvm_copy_pgtbl(parent->mm->pgtbl, child->mm->pgtbl, parent->mm->heap_top,
                                  parent->mm->ustack_npage, parent->mm->mmap);
    mm_tlb_shootdown(parent->mm);
    if (copy_ret < 0) {
        spinlock_release(&parent->mm->lk);
        proc_free(child); // 销毁子进程的页表, 共享页面的引用数随之恢复
        spinlock_release(&child->lk);
        return -1;
    }
    /* 页表和下面的记录必须是同一时刻的, 中间不能放锁: 否则别的线程的munmap会在子进程里留下没有记录的页 */
    child->mm->heap_top = parent->mm->heap_top;
    child->mm->heap_base = parent->mm->heap_base;
    child->mm->ustack_npage = parent->mm->ustack_npage;
    memmove(child->name, parent->name, sizeof(child->name));

    mmap_region_t **list = &child->mm->mmap;
    for (mmap_region_t *src = parent->mm->mmap; src != NULL; src = src->next) {
        mmap_region_t *node = mmap_region_alloc();
        if (node == NULL) { // mmap节点耗尽: 回收已经构建好的部分, fork失败
            spinlock_release(&parent->mm->lk);
            proc_free(child);
            spinlock_release(&child->lk);
            return -1;
        }
        node->begin = src->begin;
        node->npages = src->npages;
        node->next = NULL;
        *list = node;
        list = &(node->next);
    }
    spinlock_release(&parent->mm->lk);

    // 子进程继承父进程的打开文件(共享file, 引用数+1)和工作目录: 新建一个文件表, 复制父进程的
    child->files = files_alloc();
    if (child->files == NULL) {
        proc_free(child);
        spinlock_release(&child->lk);
        return -1;
    }
    spinlock_acquire(&parent->files->lk);
    for (int i = 0; i < N_OPEN_FILE_PER_PROC; i++) {
        if (parent->files->open_file[i] != NULL)
            child->files->open_file[i] = file_dup(parent->files->open_file[i]);
    }
    child->files->cwd = inode_dup(parent->files->cwd);
    spinlock_release(&parent->files->lk);

    // 此时parent->tf->epc已经指向ecall的下一条指令(见trap_user_handler), 直接复制即可
    memmove(child->tf, parent->tf, sizeof(*child->tf));
    child->tf->a0 = 0;
    fpu_save(parent);
    child->fpu = parent->fpu;

    signal_fork(parent, child); // 继承信号处理方式和进程组

    child->parent = parent->leader; // 父子关系记在组长上: 任何一个线程fork出的子进程都属于整个进程
    int pid = child->pid;
    child->base_prio = parent->base_prio; // 子进程继承父进程的基础优先级
    child->state = RUNNABLE;
    sched_make_runnable(child, SCHED_NEW);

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
    sched_make_runnable(p, SCHED_YIELD);
    proc_sched();

    spinlock_release(&p->lk);
}

/*
    叫醒线程组(组长leader)中所有睡在chan上的线程 (Astra拓展十二)
    调用者持有leader->lk; 其他线程的锁在这里获取 (加锁顺序: 组长 -> 组内线程), 跳过当前线程
*/
void group_wakeup(proc_t *leader, void *chan)
{
    for (int i = 0; i < N_PROC; i++) {
        proc_t *q = &proc_list[i];
        if (q->leader != leader || q == myproc())
            continue;
        if (q != leader)
            spinlock_acquire(&q->lk);
        if (q->state == SLEEPING && q->sleep_space == chan) {
            q->state = RUNNABLE;
            sched_make_runnable(q, SCHED_WAKEUP);
        }
        if (q != leader)
            spinlock_release(&q->lk);
    }
}

/*
    唤醒在waitpid中等待子进程的父进程
    由proc_exit调用; p是父进程的组长 (调用者持有p->lk)
    有了线程以后, 等待子进程的可能是组里的任何一个线程, 它们都睡在组长上 (见proc_waitpid)
*/
static void proc_try_wakeup(proc_t *p)
{
    group_wakeup(p, p);
}

/*
    当父进程退出时, 让它的所有子进程认proczero为父
    因为proczero永不退出, 可以回收子进程的资源
    作业控制 (Astra拓展十一): 被停止的子进程再也没有人会让它继续 (shell已经退出),
    和POSIX对"孤儿进程组"的规定一样, 给它发SIGHUP和SIGCONT: 默认动作是终止, 不会永远停在那里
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
        if (p->state == STOPPED) {
            signal_send_locked(p, SIGHUP);
            signal_send_locked(p, SIGCONT);
        }
        spinlock_release(&p->lk);
    }
    spinlock_release(&proczero->lk);
}

/*
    进程退出 (exit系统调用、致命信号、非法访问)
    整个进程(线程组)都要退出: 第一个调用者决定退出码, 并给组里其他线程发SIGKILL;
    然后和普通的线程退出一样离开 (thread_finish), 最后一个离开的线程让进程成为僵尸
*/
void proc_exit(int exit_code)
{
    proc_t *p = myproc();

    // proczero是所有孤儿进程的收养者, 它没有父进程, 退出意味着系统无法继续运行
    if (p == proczero)
        panic("proc_exit: proczero exiting");

    proc_t *leader = p->leader;
    spinlock_acquire(&leader->lk);
    bool first = !leader->group_exiting;
    if (first) {
        leader->group_exiting = true;
        leader->exit_code = exit_code;
    }
    bool others = leader->nlive > 1;
    spinlock_release(&leader->lk);
    if (first && others)
        group_kill_others(p);

    thread_finish(p, exit_code);
}

/*
    exec之前让当前线程成为进程里唯一的线程 (Astra拓展十二)
    只支持主线程exec (其他线程exec时要接管组长的pid和父子关系, 没有实现)
    其他线程收到SIGKILL; 为了不让它们的退出被当成整个进程的退出, 期间把group_exiting置位, 结束后恢复
    在文件系统操作(begin_op)之外调用: 被杀的线程可能正在等待日志提交, 而提交要等所有进行中的操作结束
    成功返回0; 不是主线程、进程正在退出、等待期间自己也被kill返回-1
*/
int thread_exec_prepare(void)
{
    proc_t *p = myproc();
    proc_t *leader = p->leader;
    if (p != leader)
        return -1;

    spinlock_acquire(&leader->lk);
    if (leader->nlive == 1) {
        spinlock_release(&leader->lk);
        return 0;
    }
    if (leader->group_exiting) {
        spinlock_release(&leader->lk);
        return -1;
    }
    leader->group_exiting = true;
    spinlock_release(&leader->lk);

    group_kill_others(p);

    spinlock_acquire(&leader->lk);
    while (leader->nlive > 1 && !(p->sig_pending & SIG_BIT(SIGKILL)))
        proc_sleep(&leader->nlive, &leader->lk); /* 线程结束时叫醒 (见thread_finish) */
    int ret = leader->nlive == 1 ? 0 : -1;
    if (ret == 0) {
        group_free_threads(leader); /* 它们都已经是僵尸 (nlive减少与成为僵尸在同一段临界区里) */
        leader->group_exiting = false;
    }
    spinlock_release(&leader->lk);
    return ret;
}

/*
    组里除p以外的线程都收到SIGKILL (exit、exec时)
    线程在返回用户态之前处理它, 走proc_exit -> thread_finish离开
*/
void group_kill_others(proc_t *p)
{
    for (int i = 0; i < N_PROC; i++) {
        proc_t *q = &proc_list[i];
        if (q == p || q->leader != p->leader)
            continue;
        spinlock_acquire(&q->lk);
        if (q->leader == p->leader && q->state != UNUSED && q->state != ZOMBIE)
            signal_send_locked(q, SIGKILL);
        spinlock_release(&q->lk);
    }
}

/*
    一个线程离开 (Astra拓展十二)
    RUNNING -> ZOMBIE
    - 还有别的线程活着: 只有这个线程成为僵尸, code留给thread_join; 叫醒在join中等待的线程
    - 最后一个线程: 进程结束 -- 子进程过继给proczero, 进程的退出码记在组长上, 叫醒父进程;
      父进程在waitpid中回收组长和组里剩下的僵尸线程
*/
void thread_finish(proc_t *p, int code)
{
    cons_proc_exit(p->pid); // 如果它把控制台设成了原始模式, 恢复行模式

    // 放弃打开文件表; 最后一个使用它的线程关闭所有文件、放弃工作目录 (见files_put)
    files_t *files = p->files;
    p->files = NULL;
    files_put(files);

    proc_t *leader = p->leader;
    spinlock_acquire(&leader->lk);
    bool last = --leader->nlive == 0;
    if (!last) {
        if (p != leader) {
            spinlock_acquire(&p->lk);
            p->exit_code = code; // 组长的exit_code是整个进程的, 不能被覆盖; 组长不能被join
        }
        p->state = ZOMBIE;
        group_wakeup(leader, &leader->nlive); // 在thread_join中等待的线程
        if (p != leader)
            spinlock_release(&leader->lk);
        proc_sched();
        panic("thread_finish: zombie thread scheduled");
    }
    if (!leader->group_exiting)
        leader->exit_code = code; // 没有人调用exit, 最后一个线程的退出码就是进程的
    spinlock_release(&leader->lk);

    tty_session_exit(leader->pid); // 它是某个伪终端的会话首进程: 挂断那个终端

    proc_reparent(leader);

    // 读取父指针时持组长的锁，但必须在取得父锁前放开它 (加锁顺序: 父 -> 组长 -> 组内线程)
    for (;;) {
        spinlock_acquire(&leader->lk);
        proc_t *parent = leader->parent;
        spinlock_release(&leader->lk);

        spinlock_acquire(&parent->lk);
        spinlock_acquire(&leader->lk);
        if (p != leader)
            spinlock_acquire(&p->lk);

        if (leader->parent != parent) {
            // 等锁期间可能被过继，按新的父子关系重试。
            if (p != leader)
                spinlock_release(&p->lk);
            spinlock_release(&leader->lk);
            spinlock_release(&parent->lk);
            continue;
        }

        if (p != leader)
            p->exit_code = code;
        p->state = ZOMBIE;

        proc_try_wakeup(parent);
        if (p != leader)
            spinlock_release(&leader->lk);
        spinlock_release(&parent->lk);

        proc_sched();
        panic("thread_finish: zombie scheduled");
    }
}

/*
    当前进程被停止信号停止 (作业控制, Astra拓展十一; 由signal_deliver调用)
    RUNNING -> STOPPED, 叫醒在waitpid中等待的父进程; 直到SIGCONT或SIGKILL把它放回就绪队列才返回
    加锁顺序与proc_exit相同: 先父后子
*/
void proc_stop(int sig)
{
    proc_t *p = myproc();

    proc_t *leader = p->leader;
    for (;;) {
        spinlock_acquire(&leader->lk);
        proc_t *parent = leader->parent; // 线程自己没有parent, 父进程记在组长上
        spinlock_release(&leader->lk);

        spinlock_acquire(&parent->lk);
        spinlock_acquire(&p->lk);
        if (leader->parent != parent) { // 等锁期间被过继了, 重试
            spinlock_release(&p->lk);
            spinlock_release(&parent->lk);
            continue;
        }
        // 取出停止信号之后已经收到了SIGCONT或SIGKILL: 不必再停
        if (p->cont_seen || (p->sig_pending & SIG_BIT(SIGKILL))) {
            spinlock_release(&p->lk);
            spinlock_release(&parent->lk);
            return;
        }
        p->state = STOPPED;
        p->stop_sig = sig;
        p->stop_reported = false;
        proc_try_wakeup(parent);
        spinlock_release(&parent->lk);

        proc_sched(); // 被继续以后从这里返回 (状态已经由调度器改成RUNNING)
        spinlock_release(&p->lk);
        return;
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
    return proc_waitpid(-1, user_addr, false, false);
}

/*
    等待子进程退出的通用版本 (sys_waitpid)
    pid == -1 等待任意一个子进程, 否则只等待这个pid的子进程
    nohang为true时不睡眠: 没有已经退出的(符合条件的)子进程就返回0
    untraced为true时, 被停止的子进程也报告 (每次停止报告一次, 状态为WAIT_STOPPED_STATUS(信号), 不回收)
    返回回收(或报告停止)的子进程pid; 没有符合条件的子进程(或者被kill了)返回-1
    shell用它分别等待前台命令(指定pid)和回收后台任务(-1 + nohang), 两者互不干扰
*/
int proc_waitpid(int pid, uint64 user_addr, bool nohang, bool untraced)
{
    proc_t *me = myproc();
    proc_t *parent = me->leader; // 子进程属于整个进程: 任何线程都可以等待, 都睡在组长上

    spinlock_acquire(&parent->lk);
    while (1) {
        bool have_child = false;

        for (int i = 0; i < N_PROC; i++) {
            proc_t *child = &proc_list[i];
            if (child->parent != parent || (pid != -1 && child->pid != pid))
                continue;

            spinlock_acquire(&child->lk);
            have_child = true;
            if (untraced && child->state == STOPPED && !child->stop_reported) {
                int cpid = child->pid;
                int status = WAIT_STOPPED_STATUS(child->stop_sig);
                if (user_addr != 0 &&
                    uvm_copyout(parent->mm->pgtbl, user_addr, (uint64)&status, sizeof(status)) < 0) {
                    spinlock_release(&child->lk);
                    spinlock_release(&parent->lk);
                    return -1;
                }
                child->stop_reported = true;
                spinlock_release(&child->lk);
                spinlock_release(&parent->lk);
                return cpid;
            }
            if (child->state == ZOMBIE && group_all_zombie(child)) {
                int pid = child->pid;
                // 把退出状态交给用户; 用户地址非法时不回收子进程, 返回-1
                if (user_addr != 0 &&
                    uvm_copyout(parent->mm->pgtbl, user_addr, (uint64)&child->exit_code, sizeof(child->exit_code)) < 0) {
                    spinlock_release(&child->lk);
                    spinlock_release(&parent->lk);
                    return -1;
                }
                group_free_threads(child); // 组里没有被join的僵尸线程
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
        if (me->sig_pending & ~me->sig_blocked) { // 有信号要处理: 不再等待 (这里不加锁只是提前检查, 睡下之前由proc_sleep_intr在锁内再查一次)
            spinlock_release(&parent->lk);
            proc_mark_interrupted();
            return -1;
        }
        if (nohang) { // 有子进程, 但都还没有退出
            spinlock_release(&parent->lk);
            return 0;
        }

        proc_sleep_intr(parent, &parent->lk);
    }
}

/*
    组长是僵尸时, 进程是否已经完全结束: 所有线程都退出了, 组里没有还在运行的线程
    (最后一个线程把nlive减到0以后, 还要拿到父进程的锁才成为僵尸) 调用者持有leader->lk
*/
static bool group_all_zombie(proc_t *leader)
{
    if (leader->nlive != 0)
        return false;
    for (int i = 0; i < N_PROC; i++) {
        proc_t *q = &proc_list[i];
        if (q == leader || q->leader != leader)
            continue;
        spinlock_acquire(&q->lk);
        bool alive = q->leader == leader && q->state != UNUSED && q->state != ZOMBIE;
        spinlock_release(&q->lk);
        if (alive)
            return false;
    }
    return true;
}

/* 回收组里剩下的僵尸线程 (没有被thread_join的); 调用者持有leader->lk */
static void group_free_threads(proc_t *leader)
{
    for (int i = 0; i < N_PROC; i++) {
        proc_t *q = &proc_list[i];
        if (q == leader || q->leader != leader)
            continue;
        spinlock_acquire(&q->lk);
        if (q->leader == leader && q->state == ZOMBIE)
            proc_free(q);
        spinlock_release(&q->lk);
    }
}

/* 当前进程睡在sleep_space上, 被唤醒后返回 (持有p->lk) */
static void sleep_locked(proc_t *p, void *sleep_space)
{
    p->sleep_space = sleep_space;
    p->state = SLEEPING;
    proc_sched();
    p->sleep_space = NULL;
}

/*
    进程等待sleep_space对应的资源, 进入睡眠状态
    RUNNING -> SLEEPING
    用于不可被信号打断的等待 (磁盘I/O、睡眠锁、日志); 可以被打断的等待用proc_sleep_intr
*/
void proc_sleep(void *sleep_space, spinlock_t *lock)
{
    proc_t *p = myproc();

    if (lock != &p->lk) {
        spinlock_acquire(&p->lk);
        spinlock_release(lock);
    }

    sleep_locked(p, sleep_space);

    if (lock != &p->lk) {
        spinlock_release(&p->lk);
        spinlock_acquire(lock);
    }
}

/*
    可被信号打断的睡眠: 有信号要处理时不睡, 立即返回 (调用者的等待循环会重新检查信号)
    只在睡眠之前用proc_signal_pending检查是不够的: 信号可能恰好落在"检查"与"睡下"之间, 这时进程还是RUNNING,
    发送者只标记、不唤醒, 进程随后睡下就再也没有人叫醒它 (连SIGKILL也杀不掉)。
    发送者在p->lk内标记信号并检查状态, 所以这里在同一段持有p->lk的临界区里检查信号、改成SLEEPING:
    信号要么在检查之前(不睡), 要么在睡下之后(发送者负责叫醒)
*/
void proc_sleep_intr(void *sleep_space, spinlock_t *lock)
{
    proc_t *p = myproc();

    if (lock != &p->lk)
        spinlock_acquire(&p->lk);
    if (p->sig_pending & ~p->sig_blocked) {
        if (lock != &p->lk)
            spinlock_release(&p->lk);
        return;
    }
    if (lock != &p->lk)
        spinlock_release(lock);

    sleep_locked(p, sleep_space);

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

        if (p->state == SLEEPING && p->sleep_space == sleep_space) {
            p->state = RUNNABLE;
            sched_make_runnable(p, SCHED_WAKEUP);
        }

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

    // 浮点寄存器马上会被别的进程使用: 存起来, 下次返回用户态时再装入
    fpu_save(p);
    p->fpu_in_mem = true;

    // 切换为调度器进程
    swtch(&p->ctx, &cpu->ctx);

    mycpu()->origin = origin;
}

/*
    调度器 (每个核一个, 永不返回)
    RUNNABLE->RUNNING
    选择哪个进程由sched.c的多级反馈队列决定; 编译时加SCHED=rr则使用基础版本的做法:
    每次从头遍历进程表, 遇到RUNNABLE就运行
*/
void proc_scheduler()
{
    cpu_t *cpu = mycpu();
    cpu->proc = NULL;

#ifdef SCHED_RR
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
#else
    while (1) {
        // 取队头必须在关中断时进行: 否则"队列为空"和"wfi"之间到来的中断会被错过, 核会睡到下一个时钟
        intr_off();
        proc_t *p = sched_pick();
        if (p == NULL) {
            asm volatile("wfi"); // 没有可运行的进程: 睡眠直到有中断(时钟/IPI/外设)
            intr_on();
            continue;
        }
        intr_on();

        // p已经不在队列里, 状态一定是RUNNABLE (只有调度器会把它改成RUNNING)
        spinlock_acquire(&p->lk);
        assert(p->state == RUNNABLE, "proc_scheduler: queued process not runnable");
        p->state = RUNNING;
        cpu->proc = p;
        sched_run_begin(p);

        swtch(&cpu->ctx, &p->ctx);

        /* 在放开p->lk之前记账: 放开之后p可能马上在另一个核上开始运行, 改写run_start */
        sched_run_end(p);
        cpu->proc = NULL;
        spinlock_release(&p->lk);
        sched_cpu_idle();
    }
#endif
}

/*
    读取进程的调度统计信息, 写到用户地址user_addr (schedstat_t)
    pid为0表示调用者自己; 找不到进程或者用户地址非法返回-1
*/
int proc_schedstat(int pid, uint64 user_addr)
{
    proc_t *me = myproc();
    schedstat_t st;
    proc_t *target = NULL;

    for (int i = 0; i < N_PROC; i++) {
        proc_t *p = &proc_list[i];
        spinlock_acquire(&p->lk);
        if (p->state != UNUSED && p->pid == (pid == 0 ? me->pid : pid)) {
            st.pid = p->pid;
            st.state = p->state;
            target = p;
            sched_get_stat(p, &st.prio, &st.base_prio, &st.cpu_ticks, &st.nsched);
            spinlock_release(&p->lk);
            break;
        }
        spinlock_release(&p->lk);
    }
    (void)target;
    if (target == NULL)
        return -1;
    return uvm_copyout(me->mm->pgtbl, user_addr, (uint64)&st, sizeof(st)) < 0 ? -1 : 0;
}

/*
    读取进程表第slot个槽位的进程信息, 写到用户地址user_addr (procinfo_t)
    槽位空闲时pid为0; slot越界或者用户地址非法返回-1
    ps命令从0开始逐个槽位读取, 直到返回-1
*/
int proc_info(int slot, uint64 user_addr)
{
    if (slot < 0 || slot >= N_PROC)
        return -1;

    procinfo_t info;
    memset(&info, 0, sizeof(info));
    proc_t *p = &proc_list[slot];

    spinlock_acquire(&p->lk);
    if (p->state != UNUSED) {
        info.pid = p->pid;
        proc_t *leader = p->leader != NULL ? p->leader : p;
        proc_t *pp = p == leader ? p->parent : leader->parent; /* 线程的父进程记在组长上 (读指针不加组长的锁, 只用于显示) */
        info.ppid = pp != NULL ? pp->pid : 0;
        info.tgid = leader->pid;
        info.state = p->state;
        info.pgid = p->pgid;
        for (int i = 0; i < PROC_NAME_LEN - 1 && p->name[i]; i++)
            info.name[i] = p->name[i];
        int base_prio;
        uint64 nsched;
        sched_get_stat(p, &info.prio, &base_prio, &info.cpu_ticks, &nsched);

        // 地址空间大小: 代码+数据+堆, 用户栈, mmap区域 (这些字段由进程自己修改, 这里只读取, 数值可能稍有滞后)
        if (p->state != ZOMBIE) {
            uint64 pages = (p->mm->heap_top + PGSIZE - 1) / PGSIZE - USER_BASE / PGSIZE + p->mm->ustack_npage;
            int guard = 0;
            for (mmap_region_t *r = p->mm->mmap; r != NULL && guard < 256; r = r->next, guard++)
                pages += r->npages;
            info.vsz_pages = pages;
        }
    }
    spinlock_release(&p->lk);

    return uvm_copyout(myproc()->mm->pgtbl, user_addr, (uint64)&info, sizeof(info)) < 0 ? -1 : 0;
}

