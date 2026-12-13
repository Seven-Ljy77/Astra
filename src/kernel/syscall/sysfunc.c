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

/* 读取用户字符串, 地址非法或超过maxlen仍无'\0'时返回false */
static bool fetch_str(uint64 addr, char *buf, int maxlen)
{
    for (int i = 0; i < maxlen; i++, addr++) {
        /* 进入新的一页时检查一次 */
        if ((i == 0 || addr % PGSIZE == 0) && !user_range_ready(addr, 1, PTE_R))
            return false;
        uvm_copyin(myproc()->pgtbl, (uint64)&buf[i], addr, 1);
        if (buf[i] == '\0')
            return true;
    }
    return false;
}

/* 读取第n个参数指向的路径 */
static bool arg_path(int n, char *path)
{
    uint64 addr;
    arg_uint64(n, &addr);
    return fetch_str(addr, path, STR_MAXLEN + 1);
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

    if (new_heap_top == 0 || new_heap_top == proc->heap_top)
        return proc->heap_top;

    if (new_heap_top > MMAP_BEGIN || new_heap_top < 0x2000)
        return -1;
    
    uint64 heap_top_delta_uint64 = new_heap_top > proc->heap_top ? new_heap_top - proc->heap_top : proc->heap_top - new_heap_top;
    if (heap_top_delta_uint64 > 0xffffffffULL)
        return -1;
    
    uint32 heap_top_delta_uint32 = (uint32)(heap_top_delta_uint64);

    if (new_heap_top > proc->heap_top) {
        new_heap_top = uvm_heap_grow(proc->pgtbl , proc->heap_top , heap_top_delta_uint32 , PTE_R | PTE_W);
    }
    else {
        new_heap_top = uvm_heap_ungrow(proc->pgtbl , proc->heap_top , heap_top_delta_uint32);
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
    char path[STR_MAXLEN + 1];
    uint64 uargv, uarg;
    char *argv[ELF_MAXARGS + 1];

    if (!arg_path(0, path))
        return -1;
    arg_uint64(1, &uargv);

    /* 参数先整体拷进内核的一页: 旧地址空间在exec中会被销毁 */
    char *page = pmem_alloc(true);
    uint64 ret = -1;
    int argc = 0;

    while (1) {
        if (!user_range_ready(uargv + argc * sizeof(uint64), sizeof(uint64), PTE_R))
            goto out;
        uvm_copyin(myproc()->pgtbl, (uint64)&uarg, uargv + argc * sizeof(uint64), sizeof(uint64));
        if (uarg == 0)
            break;
        if (argc >= ELF_MAXARGS)
            goto out;
        argv[argc] = page + argc * ELF_MAXARG_LEN;
        if (!fetch_str(uarg, argv[argc], ELF_MAXARG_LEN))
            goto out;
        argc++;
    }
    argv[argc] = NULL;

    ret = proc_exec(path, argv);

out:
    pmem_free((uint64)page, true);
    return ret;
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
    char path[STR_MAXLEN + 1];
    uint32 open_mode;

    if (!arg_path(0, path))
        return -1;
    arg_uint32(1, &open_mode);

    file_t *file = file_open(path, open_mode);
    if (file == NULL)
        return -1;

    uint32 fd = alloc_fd(file);
    if (fd == (uint32)-1) {
        file_close(file);
        return -1;
    }
    return fd;
}

/*
    关闭文件
    uint32 fd
    成功返回0, 失败返回-1
*/
uint64 sys_close()
{
    uint32 fd;
    file_t *file;

    if (arg_fd(0, &fd, &file) < 0)
        return -1;
    myproc()->open_file[fd] = NULL;
    file_close(file);
    return 0;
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
    file_t *file;
    uint32 len;
    uint64 addr;

    if (arg_fd(0, NULL, &file) < 0)
        return 0;
    arg_uint32(1, &len);
    arg_uint64(2, &addr);
    if (!user_range_ready(addr, len, PTE_W))
        return 0;

    return file_read(file, len, addr, true);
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
    file_t *file;
    uint32 len;
    uint64 addr;

    if (arg_fd(0, NULL, &file) < 0)
        return 0;
    arg_uint32(1, &len);
    arg_uint64(2, &addr);
    if (!user_range_ready(addr, len, PTE_R))
        return 0;

    return file_write(file, len, addr, true);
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
    file_t *file;
    uint32 offset, flag;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    arg_uint32(1, &offset);
    arg_uint32(2, &flag);
    if (flag != FILE_LSEEK_SET && flag != FILE_LSEEK_ADD && flag != FILE_LSEEK_SUB)
        return -1;

    return file_lseek(file, offset, flag);
}

/*
    复制文件控制权
    uinr32 fd
    成功返回new_fd, 失败返回-1
*/
uint64 sys_dup()
{
    file_t *file;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    uint32 fd = alloc_fd(file);
    if (fd == (uint32)-1)
        return -1;
    file_dup(file);
    return fd;
}

/*
    获取文件信息
    uint32 fd
    uint64 addr
    成功返回0, 失败返回-1
*/
uint64 sys_fstat()
{
    file_t *file;
    uint64 addr;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    arg_uint64(1, &addr);
    if (!user_range_ready(addr, sizeof(file_stat_t), PTE_W))
        return -1;

    return file_get_stat(file, addr);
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
    file_t *file;
    uint64 addr;
    uint32 len;

    if (arg_fd(0, NULL, &file) < 0 || !file->readable)
        return -1;
    arg_uint64(1, &addr);
    arg_uint32(2, &len);
    if (!user_range_ready(addr, len, PTE_W))
        return -1;

    inode_lock(file->ip);
    bool is_dir = (file->ip->disk_info.type == INODE_TYPE_DIR);
    inode_unlock(file->ip);
    if (!is_dir)
        return -1;

    return file_read(file, len, addr, true);
}

/*
    创建目录
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_mkdir()
{
    char path[STR_MAXLEN + 1];

    if (!arg_path(0, path))
        return -1;
    inode_t *ip = path_create_inode(path, INODE_TYPE_DIR, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
    if (ip == NULL)
        return -1;
    inode_put(ip);
    return 0;
}

/*
    修改当前工作目录
    char *new_path
    成功返回0, 失败返回-1
*/
uint64 sys_chdir()
{
    char path[STR_MAXLEN + 1];

    if (!arg_path(0, path))
        return -1;
    inode_t *ip = path_to_inode(path);
    if (ip == NULL)
        return -1;

    inode_lock(ip);
    bool is_dir = (ip->disk_info.type == INODE_TYPE_DIR);
    inode_unlock(ip);
    if (!is_dir) {
        inode_put(ip);
        return -1;
    }

    proc_t *p = myproc();
    inode_put(p->cwd);
    p->cwd = ip;
    return 0;
}

/*
    打印当前工作目录的绝对路径
    成功返回0, 失败返回-1
*/
uint64 sys_print_cwd()
{
    char path[STR_MAXLEN + 1];

    uint32 offset = inode_to_path(myproc()->cwd, path, sizeof(path));
    if (offset == (uint32)-1)
        return -1;
    printf("current work directory = %s\n", path + offset);
    return 0;
}

/*
    新建链接
    char *old_path
    char *new_path
    成功返回0, 失败返回-1
*/
uint64 sys_link()
{
    char old_path[STR_MAXLEN + 1], new_path[STR_MAXLEN + 1];

    if (!arg_path(0, old_path) || !arg_path(1, new_path))
        return -1;
    return path_link(old_path, new_path) == 0 ? 0 : -1;
}


/*
    删除链接 (可能触发删除文件)
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_unlink()
{
    char path[STR_MAXLEN + 1];

    if (!arg_path(0, path))
        return -1;
    return path_unlink(path) == 0 ? 0 : -1;
}