#include "mod.h"

/*
    检查用户区间[addr, addr+len)能否按perm访问
    尚未分配的用户栈页在这里补上 (内核copyin/copyout不会触发缺页异常)
*/
static bool user_range_ready(uint64 addr, uint32 len, int perm)
{
    proc_t *p = myproc();
    int need = PTE_V | PTE_U | perm;

    if (addr >= VA_MAX || len >= VA_MAX - addr)
        return false;

    for (uint64 va = ALIGN_DOWN(addr, PGSIZE); va < addr + len; va += PGSIZE) {
        pte_t *pte = vm_getpte(p->pgtbl, va, false);
        if (pte == NULL || (*pte & PTE_V) == 0) {
            uint64 npage = uvm_ustack_grow(p->pgtbl, p->ustack_npage, va);
            if (npage == (uint64)-1)
                return false;
            p->ustack_npage = npage;
            pte = vm_getpte(p->pgtbl, va, false);
        }
        if (pte == NULL || (*pte & need) != need)
            return false;
    }
    return true;
}

/*
    用户堆空间伸缩
    uint64 new_heap_top (如果是0, 代表查询当前堆顶位置)
    成功返回new_heap_top, 失败返回-1
*/
uint64 sys_brk()
{
    proc_t *proc = myproc();
    uint64 new_heap_top ;
    arg_uint64(0 , &new_heap_top);

    if (new_heap_top == 0) {
        printf("look event: ret_heap_top = %x\n" , proc->heap_top);
        vm_print(proc->pgtbl);
        return proc->heap_top;
    }

    if (new_heap_top == proc->heap_top) {
        printf("equal event: ret_heap_top = %x\n" , proc->heap_top);
        vm_print(proc->pgtbl);
        return proc->heap_top;
    }

    if (new_heap_top > MMAP_BEGIN || new_heap_top < 0x2000)
        return -1;
    
    uint64 heap_top_delta_uint64 = new_heap_top > proc->heap_top ? new_heap_top - proc->heap_top : proc->heap_top - new_heap_top;
    if (heap_top_delta_uint64 > 0xffffffffULL)
        return -1;
    
    uint32 heap_top_delta_uint32 = (uint32)(heap_top_delta_uint64);

    if (new_heap_top > proc->heap_top) {
        new_heap_top = uvm_heap_grow(proc->pgtbl , proc->heap_top , heap_top_delta_uint32 , PTE_R | PTE_W);
        printf("grow event: ret_heap_top = %x\n" , proc->heap_top);
        vm_print(proc->pgtbl);
    }
    else {
        new_heap_top = uvm_heap_ungrow(proc->pgtbl , proc->heap_top , heap_top_delta_uint32);
        printf("ungrow event: ret_heap_top = %x\n" , proc->heap_top);
        vm_print(proc->pgtbl);
    }

    if (new_heap_top == -1)
        return -1;

    proc->heap_top = new_heap_top;
    return new_heap_top;
}

/*
    增加一段内存映射
    uint64 start 起始地址
    uint32 len   范围 (字节,需检查是否是page-aligned)
    成功返回映射空间的起始地址, 失败返回-1
*/
uint64 sys_mmap()
{
    uint64 start ;
    uint32 len ;

    arg_uint64(0 , &start);
    arg_uint32(1 , &len);

    if (start % PGSIZE !=0 || len % PGSIZE != 0 || len == 0)
        return -1;

    if (start != 0) {
        if (start < MMAP_BEGIN || start >= MMAP_END)
            return (uint64)-1;
        if (len > MMAP_END - start)
            return (uint64)-1;
    }
    uint64 result = uvm_mmap(start , len / PGSIZE , PTE_R | PTE_W | PTE_U);

    proc_t *proc = myproc();
    uvm_show_mmaplist(proc->mmap);
    vm_print(proc->pgtbl);
    printf("\n");
    
    return result;
}

/*
    解除一段内存映射
    uint64 start 起始地址
    uint32 len   范围 (字节, 需检查是否是page-aligned)
    成功返回0 失败返回-1
*/
uint64 sys_munmap()
{
    uint64 start ;
    uint32 len ;

    arg_uint64(0 , &start);
    arg_uint32(1 , &len);

    if (start % PGSIZE !=0 || len % PGSIZE != 0 || len == 0)
        return -1;

    if (start != 0) {
        if (start < MMAP_BEGIN || start >= MMAP_END)
            return (uint64)-1;
        if (len > MMAP_END - start)
            return (uint64)-1;
    }
    uint64 result = uvm_munmap(start , len / PGSIZE);

    proc_t *proc = myproc();
    uvm_show_mmaplist(proc->mmap);
    vm_print(proc->pgtbl);
    printf("\n");

    return result;
}

/*
    进程复制
    返回子进程的pid
*/
uint64 sys_fork()
{
    return proc_fork();
}

/*
    等待子进程退出
    uint64 addr_exit_state
*/
uint64 sys_wait()
{
    uint64 addr_exit_state;
    arg_uint64(0 , &addr_exit_state);
    return proc_wait(addr_exit_state);
}

/*
    进程退出
    int exit_code
    不返回
*/
uint64 sys_exit()
{
    uint32 exit_code ;
    arg_uint32(0 , &exit_code);
    proc_exit(exit_code);
    panic("sys_exit: returned");

    // 其实不会返回，为了防止编译报错
    return 0;
}

/*
    让进程睡眠一段时间
    uint32 ntick (1个tick大约0.1秒)
    成功返回0
*/
uint64 sys_sleep()
{
    uint64 ntick;
    arg_uint64(0, &ntick);
    timer_wait(ntick);
    return 0;
}

/*
    返回当前进程的pid
*/
uint64 sys_getpid()
{
    return myproc()->pid;
}

/*
    执行ELF文件以替换当前进程的内容
    char *path
    char **argv
    成功返回argc, 失败返回-1
*/
uint64 sys_exec()
{
}

/* 构建fd->file的映射, 返回fd */
static uint32 alloc_fd(file_t *file)
{
    proc_t *p = myproc();
    for (uint32 i = 0; i < N_OPEN_FILE_PER_PROC; i++)
    {
        if (p->open_file[i] == NULL) {
            p->open_file[i] = file;
            return i;
        }
    }
    return -1;
}

/*
    打开或创建文件
    char *path
    uint32 open_mode
    成功返回fd, 失败返回-1
*/
uint64 sys_open()
{
}

/*
    关闭文件
    uint32 fd
    成功返回0, 失败返回-1
*/
uint64 sys_close()
{
}

/*
    读取文件内容
    uint32 fd
    uint32 len
    uint64 addr
    成功返回读到的字节数, 失败返回0
*/
uint64 sys_read()
{
}

/*
    写入文件内容
    uint32 fd
    uint32 len
    uint64 addr
    成功返回写入的字节数, 失败返回0
*/
uint64 sys_write()
{

}

/*
    调整读写指针位置
    uint32 fd
    uint32 offset
    uint32 flag
    成功返回新的偏移量, 失败返回-1
*/
uint64 sys_lseek()
{

}

/*
    复制文件控制权
    uinr32 fd
    成功返回new_fd, 失败返回-1
*/
uint64 sys_dup()
{

}

/*
    获取文件信息
    uint32 fd
    uint64 addr
    成功返回0, 失败返回-1
*/
uint64 sys_fstat()
{
}

/*
    获取目录中的所有目录项信息
    uint32 fd
    uint64 addr
    uint32 buffer_len
    成功返回读到的字节数, 失败返回-1
*/
uint64 sys_get_dentries()
{
}

/*
    创建目录
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_mkdir()
{
}

/*
    修改当前工作目录
    char *new_path
    成功返回0, 失败返回-1
*/
uint64 sys_chdir()
{
}

/*
    打印当前工作目录的绝对路径
    成功返回0, 失败返回-1
*/
uint64 sys_print_cwd()
{
}

/*
    新建链接
    char *old_path
    char *new_path
    成功返回0, 失败返回-1
*/
uint64 sys_link()
{
}


/*
    删除链接 (可能触发删除文件)
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_unlink()
{
}