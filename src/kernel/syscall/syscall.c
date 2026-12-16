/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 跳转表: 系统调用号 -> 系统调用服务函数
static uint64 (*syscalls[])(void) = {
    [SYS_brk] sys_brk,
    [SYS_mmap] sys_mmap,
    [SYS_munmap] sys_munmap,
    [SYS_fork] sys_fork,
    [SYS_wait] sys_wait,
    [SYS_exit] sys_exit,
    [SYS_sleep] sys_sleep,
    [SYS_getpid] sys_getpid,
    [SYS_exec] sys_exec,
    [SYS_open] sys_open,
    [SYS_close] sys_close,
    [SYS_read] sys_read,
    [SYS_write] sys_write,
    [SYS_lseek] sys_lseek,
    [SYS_dup] sys_dup,
    [SYS_fstat] sys_fstat,
    [SYS_get_dentries] sys_get_dentries,
    [SYS_mkdir] sys_mkdir,
    [SYS_chdir] sys_chdir,
    [SYS_print_cwd] sys_print_cwd,
    [SYS_link] sys_link,
    [SYS_unlink] sys_unlink,

#ifdef LAB_SELFTEST
    /*
        Lab7 磁盘/缓冲系统的测试调用: 直接分配/释放块和inode、拿到内核buffer、绕过日志写盘,
        任何用户程序都可以用它们破坏文件系统或让内核panic, 所以只在lab7/lab8的测试(TEST!=0)中提供
    */
    [SYS_alloc_block] sys_alloc_block,
    [SYS_free_block] sys_free_block,
    [SYS_alloc_inode] sys_alloc_inode,
    [SYS_free_inode] sys_free_inode,
    [SYS_show_bitmap] sys_show_bitmap,
    [SYS_get_block] sys_get_block,
    [SYS_put_block] sys_put_block,
    [SYS_read_block] sys_read_block,
    [SYS_write_block] sys_write_block,
    [SYS_show_buffer] sys_show_buffer,
    [SYS_flush_buffer] sys_flush_buffer,
    [SYS_print_str] sys_print_str,
#endif
    [SYS_memstat] sys_memstat,
    [SYS_pipe] sys_pipe,
    [SYS_dup2] sys_dup2,
    [SYS_getcwd] sys_getcwd,
    [SYS_consmode] sys_consmode,
    [SYS_schedstat] sys_schedstat,
    [SYS_nice] sys_nice,
    [SYS_cons_wait] sys_cons_wait,
    [SYS_uname] sys_uname,
    [SYS_procinfo] sys_procinfo,
    [SYS_statfs] sys_statfs,
    [SYS_kill] sys_kill,
    [SYS_uptime] sys_uptime,
    [SYS_waitpid] sys_waitpid,
    [SYS_signal] sys_signal,
    [SYS_sigreturn] sys_sigreturn,
    [SYS_setpgid] sys_setpgid,
    [SYS_tcsetpgrp] sys_tcsetpgrp,
    [SYS_sync] sys_sync,
    [SYS_fsstat] sys_fsstat,
    [SYS_crash] sys_crash,
    [SYS_clone] sys_clone,
    [SYS_thread_exit] sys_thread_exit,
    [SYS_thread_join] sys_thread_join,
    [SYS_gettid] sys_gettid,
    [SYS_futex] sys_futex,
    [SYS_rename] sys_rename,
    [SYS_socket] sys_socket,
    [SYS_sendto] sys_sendto,
    [SYS_recvfrom] sys_recvfrom,
    [SYS_netinfo] sys_netinfo,
    [SYS_bind] sys_bind,
    [SYS_connect] sys_connect,
    [SYS_listen] sys_listen,
    [SYS_accept] sys_accept,
    [SYS_shutdown] sys_shutdown,
    [SYS_openpty] sys_openpty,
    [SYS_ttyctl] sys_ttyctl,
#ifdef PANIC_TEST
    [SYS_panictest] sys_panictest,
#endif
};

/*
    这些系统调用整个放在一个文件系统操作(事务)里 (Astra拓展九, 见fs/log.c):
    它们会修改磁盘, 或者会放下inode的引用 —— 最后一个引用消失时可能删除文件。
    read/write不在这里: 读不修改磁盘, 并且可能长时间阻塞(等键盘、等管道);
    写数据文件时由file_write自己按段开始和结束操作。exit在proc_exit里处理。
*/
static const bool in_fs_op[SYS_MAX_NUM + 1] = {
    [SYS_exec] true,
    [SYS_open] true,
    [SYS_close] true,
    [SYS_mkdir] true,
    [SYS_chdir] true,
    [SYS_print_cwd] true,
    [SYS_link] true,
    [SYS_unlink] true,
    [SYS_rename] true,
    [SYS_dup2] true,
    [SYS_getcwd] true,
};

// 基于系统调用表的请求跳转
void syscall()
{
    proc_t *p = myproc();

    int sys_num = p->tf->a7;
    if (sys_num < 0 || sys_num > SYS_MAX_NUM || syscalls[sys_num] == NULL)
    {
        // 用户程序可以传入任意系统调用号, 不能因此让内核panic
        printf("unknown syscall %d from pid = %d\n", sys_num, p->pid);
        p->tf->a0 = (uint64)-1;
    }
    else
    {
        bool op = in_fs_op[sys_num];
        /* 多线程的进程exec: 先在文件系统操作之外结束其他线程 (Astra拓展十二, 见proc/proc.c) */
        if (sys_num == SYS_exec && thread_exec_prepare() < 0) {
            p->tf->a0 = (uint64)-1;
            return;
        }
        if (op)
            begin_op();
        /* 作业控制 (Astra拓展十一): 记下第一个参数, 等待被信号打断时可以重新执行 (见proc/signal.c) */
        p->sys_a0 = p->tf->a0;
        p->sys_intr = false;
        p->tf->a0 = syscalls[sys_num]();
        p->sys_restart = p->sys_intr && sys_num != SYS_sigreturn && sys_num != SYS_exec;
        /* 放开arg_fd取文件时加的引用 (见arg_fd) */
        file_t *held = p->sys_file;
        p->sys_file = NULL;
        if (held != NULL && !op && !file_put_if_shared(held)) {
            /* 文件在这次系统调用期间被别的线程关闭了, 这是最后一个引用: 释放inode可能写磁盘, 要在文件系统操作之内 */
            begin_op();
            file_close(held);
            end_op();
        } else if (held != NULL && op) {
            file_close(held);
        }
        if (op)
            end_op();
    }
}

/*
    其他用于读取传入参数的函数
    参数分为两种,第一种是数据本身,第二种是指针
    第一种使用tf->ax传递
    第二种使用uvm_copyin 和 uvm_copyinstr 进行传递
*/

// 读取 n 号参数,它放在 an 寄存器中
static uint64 arg_raw(int n)
{
    proc_t *proc = myproc();

    switch (n)
    {
    case 0:
        return proc->tf->a0;
    case 1:
        return proc->tf->a1;
    case 2:
        return proc->tf->a2;
    case 3:
        return proc->tf->a3;
    case 4:
        return proc->tf->a4;
    case 5:
        return proc->tf->a5;
    default:
        panic("arg_raw: illegal arg num");
        return -1;
    }
}

// 读取 n 号参数, 作为 uint32 存储
void arg_uint32(int n, uint32 *ip)
{
    *ip = arg_raw(n);
}

// 读取 n 号参数, 作为 uint64 存储
void arg_uint64(int n, uint64 *ip)
{
    *ip = arg_raw(n);
}

// 读取 n 号参数指向的字符串到 buf, 字符串(含结尾的'\0')最大长度是 maxlen
// 成功返回0; 用户地址非法或者字符串过长返回-1
int arg_str(int n, char *buf, int maxlen)
{
    proc_t *p = myproc();
    uint64 addr;
    arg_uint64(n, &addr);

    return uvm_copyin_str(p->mm->pgtbl, (uint64)buf, addr, maxlen);
}

/*
    读取 n 号参数作为文件描述符, 返回它对应的文件
    成功返回0 (pfd和pfile不为NULL时被填充), fd越界或者没有打开返回-1
    多线程 (Astra拓展十二): 另一个线程可能在这次系统调用期间close同一个fd。所以在文件表的锁内取出文件并加一个引用,
    记在proc->sys_file上, 由syscall()在系统调用结束后放开; 文件因此在使用期间不会被释放 (与Linux相同,
    close只是把fd从表里拿掉, 阻塞在read上的线程不受影响)。每个系统调用最多调用一次arg_fd
*/
int arg_fd(int n, uint32 *pfd, file_t **pfile)
{
    uint32 fd;
    file_t *file;
    arg_uint32(n, &fd);

    if (fd >= N_OPEN_FILE_PER_PROC)
        return -1;

    proc_t *p = myproc();
    assert(p->sys_file == NULL, "arg_fd: called twice in one syscall");
    files_t *f = p->files;
    spinlock_acquire(&f->lk);
    file = f->open_file[fd];
    if (file != NULL)
        p->sys_file = file_dup(file);
    spinlock_release(&f->lk);
    if (file == NULL)
        return -1;

    if (pfd) *pfd = fd;
    if (pfile) *pfile = file;
    return 0;
}
