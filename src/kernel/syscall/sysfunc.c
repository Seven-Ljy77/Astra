/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

/*
    用户堆空间伸缩
    uint64 new_heap_top (如果是0, 代表查询当前堆顶位置)
    成功返回new_heap_top, 失败返回-1
*/
static uint64 brk_locked(proc_t *proc, uint64 new_heap_top);

/* 同一进程的线程共用堆: 在地址空间的锁内修改堆顶 (Astra拓展十二) */
uint64 sys_brk()
{
    proc_t *proc = myproc();
    uint64 new_heap_top ;
    arg_uint64(0 , &new_heap_top);
    spinlock_acquire(&proc->mm->lk);
    uint64 r = brk_locked(proc, new_heap_top);
    spinlock_release(&proc->mm->lk);
    return r;
}

static uint64 brk_locked(proc_t *proc, uint64 new_heap_top)
{
    if (new_heap_top == 0) {
        return proc->mm->heap_top;
    }

    if (new_heap_top == proc->mm->heap_top) {
        return proc->mm->heap_top;
    }

    if (new_heap_top > MMAP_BEGIN || new_heap_top < proc->mm->heap_base)
        return -1;
    
    uint64 heap_top_delta_uint64 = new_heap_top > proc->mm->heap_top ? new_heap_top - proc->mm->heap_top : proc->mm->heap_top - new_heap_top;
    if (heap_top_delta_uint64 > 0xffffffffULL)
        return -1;
    
    uint32 heap_top_delta_uint32 = (uint32)(heap_top_delta_uint64);

    if (new_heap_top > proc->mm->heap_top) {
        // 堆增长是懒分配的: 这里只移动堆顶, 物理页在第一次访问时由缺页处理(uvm_fault)分配
        // 但申请的页数超过全部空闲页时一定无法满足, 提前拒绝
        uint32 free_kernel_pages, free_user_pages;
        pmem_stat(&free_kernel_pages, &free_user_pages);
        if (heap_top_delta_uint32 / PGSIZE + 1 > free_user_pages)
            return -1;
    }
    else {
        new_heap_top = uvm_heap_ungrow(proc->mm , proc->mm->heap_top , heap_top_delta_uint32);
    }

    if (new_heap_top == -1)
        return -1;

    proc->mm->heap_top = new_heap_top;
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
    返回当前进程的pid: 有了线程以后是进程号, 即主线程(组长)的pid (Astra拓展十二)
*/
uint64 sys_getpid()
{
    return myproc()->leader->pid;
}

/* 当前线程号 (主线程的线程号等于进程号) */
uint64 sys_gettid()
{
    return myproc()->pid;
}

/*
    创建线程 (Astra拓展十二, 见proc/thread.c)
    uint64 entry: 用户态入口; uint64 arg: 放进a0; uint64 stack: 用户栈顶 (16字节对齐)
    返回线程号, 失败返回-1
*/
uint64 sys_clone()
{
    uint64 entry, arg, stack;
    arg_uint64(0, &entry);
    arg_uint64(1, &arg);
    arg_uint64(2, &stack);
    if (entry < USER_BASE || entry >= USTACK_TOP || stack % 16 != 0 || stack <= USER_BASE || stack > USTACK_TOP)
        return (uint64)-1;
    return (uint64)(int64)proc_clone(entry, arg, stack);
}

/* 结束当前线程: int code (thread_join取得它); 最后一个线程结束时整个进程以code退出 */
uint64 sys_thread_exit()
{
    uint32 code;
    arg_uint32(0, &code);
    proc_thread_exit((int)code);
    return 0; /* 不会到达 */
}

/*
    futex (Astra拓展十二, 见proc/thread.c)
    uint64 addr (4字节对齐的用户地址), uint32 op, uint32 val
    FUTEX_WAIT: *addr == val 时睡眠直到被唤醒, 返回0; 值已经变了返回-1; 被信号打断返回-1
    FUTEX_WAKE: 唤醒最多val个等待者, 返回唤醒的个数
*/
uint64 sys_futex()
{
    uint64 addr;
    uint32 op, val;
    arg_uint64(0, &addr);
    arg_uint32(1, &op);
    arg_uint32(2, &val);
    if (addr % 4 != 0)
        return (uint64)-1;
    if (op == FUTEX_WAIT)
        return (uint64)(int64)futex_wait(addr, val);
    if (op == FUTEX_WAKE)
        return (uint64)(int64)futex_wake(addr, (int)val);
    return (uint64)-1;
}

/* 等待同一进程的线程结束并回收: int tid, int *code; 返回tid, 失败返回-1 */
uint64 sys_thread_join()
{
    uint32 tid;
    uint64 addr;
    arg_uint32(0, &tid);
    arg_uint64(1, &addr);
    return (uint64)(int64)proc_thread_join((int)tid, addr);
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
    char *argv[ELF_MAXARGS + 1];
    uint64 uargv, uarg;

    if (arg_str(0, path, sizeof(path)) < 0)
        return -1;
    arg_uint64(1, &uargv);

    // 参数字符串全部拷贝到内核页中: 每个参数最多ELF_MAXARG_LEN字节, 最多ELF_MAXARGS个
    // (内核栈只有两页, 放不下这么多字符串)
    char *arg_page = pmem_alloc_reserve(true, 0);
    if (arg_page == NULL) // 内核页耗尽: exec失败而不是panic
        return -1;
    int ret = -1;
    int i;

    for (i = 0; i < ELF_MAXARGS; i++) {
        if (uvm_copyin(myproc()->mm->pgtbl, (uint64)&uarg, uargv + i * sizeof(uint64), sizeof(uarg)) < 0)
            goto out;
        if (uarg == 0)
            break;
        argv[i] = arg_page + i * ELF_MAXARG_LEN;
        if (uvm_copyin_str(myproc()->mm->pgtbl, (uint64)argv[i], uarg, ELF_MAXARG_LEN) < 0)
            goto out;
    }
    if (i == ELF_MAXARGS) // 参数太多: 没有遇到结尾的NULL
        goto out;
    argv[i] = NULL;

    ret = proc_exec(path, argv);
out:
    pmem_free((uint64)arg_page, true);
    return ret;
}

/* 构建fd->file的映射, 返回fd, 没有空闲的fd返回-1 */
static uint32 alloc_fd(file_t *file)
{
    files_t *f = myproc()->files;
    spinlock_acquire(&f->lk); /* 同一进程的线程共用文件表, 可能同时分配fd */
    for (uint32 i = 0; i < N_OPEN_FILE_PER_PROC; i++)
    {
        if (f->open_file[i] == NULL) {
            f->open_file[i] = file;
            spinlock_release(&f->lk);
            return i;
        }
    }
    spinlock_release(&f->lk);
    return -1;
}

/* fd仍然指向file时关闭它; 已经被别的线程关掉(或换成了别的文件)就什么都不做 */
static void close_fd_if(uint32 fd, file_t *file)
{
    if (fd >= N_OPEN_FILE_PER_PROC)
        return;
    files_t *f = myproc()->files;
    spinlock_acquire(&f->lk);
    bool mine = f->open_file[fd] == file;
    if (mine)
        f->open_file[fd] = NULL;
    spinlock_release(&f->lk);
    if (mine)
        file_close(file);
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

    if (arg_str(0, path, sizeof(path)) < 0)
        return -1;
    arg_uint32(1, &open_mode);

    file_t *file = file_open(path, open_mode);
    if (file == NULL)
        return -1;

    /* 多加一个引用: 放进fd表之后别的线程就能关闭它, 而下面还要用 (Astra拓展) */
    file_dup(file);
    uint32 fd = alloc_fd(file);
    if (fd == (uint32)-1) {
        file_close(file);
        file_close(file);
        return -1;
    }
    /* 确定open会成功之后才清空, fd用完导致的失败不能把文件内容丢掉 */
    if (open_mode & FILE_OPEN_TRUNC)
        file_truncate(file);
    file_close(file);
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

    files_t *f = myproc()->files;
    spinlock_acquire(&f->lk);
    if (f->open_file[fd] != file) { /* 另一个线程已经关闭了它 */
        spinlock_release(&f->lk);
        return -1;
    }
    f->open_file[fd] = NULL;
    spinlock_release(&f->lk);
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
    uint32 fd
    成功返回new_fd, 失败返回-1
*/
uint64 sys_dup()
{
    file_t *file;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;

    /* 先加引用再放进表: 一放进去别的线程就能关闭它, 那时引用数必须已经算上这一项 */
    file_dup(file);
    uint32 new_fd = alloc_fd(file);
    if (new_fd == (uint32)-1) {
        file_close(file); /* 不会是最后一个引用: arg_fd还持有一个 */
        return -1;
    }
    return new_fd;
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
    uint32 buffer_len;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    arg_uint64(1, &addr);
    arg_uint32(2, &buffer_len);

    if (file->type != FILE_TYPE_INODE)
        return -1;
    inode_t *ip = file->ip;
    inode_lock(ip);
    if (ip->disk_info.type != INODE_TYPE_DIR || !file->readable) {
        inode_unlock(ip);
        return -1;
    }
    uint32 len = dentry_transmit(ip, addr, buffer_len, true);
    inode_unlock(ip);
    return len;
}

/*
    创建目录
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_mkdir()
{
    char path[STR_MAXLEN + 1];

    if (arg_str(0, path, sizeof(path)) < 0)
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
    proc_t *p = myproc();

    if (arg_str(0, path, sizeof(path)) < 0)
        return -1;

    inode_t *ip = path_to_inode(path);
    if (ip == NULL)
        return -1;

    inode_lock(ip);
    bool is_dir = ip->disk_info.type == INODE_TYPE_DIR;
    inode_unlock(ip);
    if (!is_dir) {
        inode_put(ip);
        return -1;
    }

    spinlock_acquire(&p->files->lk);
    inode_t *old = p->files->cwd;
    p->files->cwd = ip;
    spinlock_release(&p->files->lk);
    inode_put(old); /* 可能写磁盘而睡眠, 放在锁外 */
    return 0;
}

/*
    打印当前工作目录的绝对路径
    成功返回0, 失败返回-1
*/
uint64 sys_print_cwd()
{
    char path[STR_MAXLEN + 1];

    inode_t *cwd = proc_cwd_get();
    uint32 offset = cwd != NULL ? inode_to_path(cwd, path, sizeof(path)) : (uint32)-1;
    if (cwd != NULL)
        inode_put(cwd);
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
    char old_path[STR_MAXLEN + 1];
    char new_path[STR_MAXLEN + 1];

    if (arg_str(0, old_path, sizeof(old_path)) < 0 || arg_str(1, new_path, sizeof(new_path)) < 0)
        return -1;
    return path_link(old_path, new_path) == 0 ? 0 : -1;
}

/*
    改名 (Astra拓展)
    char *old_path
    char *new_path
    成功返回0, 失败返回-1
*/
uint64 sys_rename()
{
    char old_path[STR_MAXLEN + 1];
    char new_path[STR_MAXLEN + 1];

    if (arg_str(0, old_path, sizeof(old_path)) < 0 || arg_str(1, new_path, sizeof(new_path)) < 0)
        return -1;
    return path_rename(old_path, new_path) == 0 ? 0 : -1;
}

/*
    删除链接 (可能触发删除文件)
    char *path
    成功返回0, 失败返回-1
*/
uint64 sys_unlink()
{
    char path[STR_MAXLEN + 1];

    if (arg_str(0, path, sizeof(path)) < 0)
        return -1;
    return path_unlink(path) == 0 ? 0 : -1;
}

/*
    从data_bitmap申请1个block (测试data_bitmap_alloc)
    返回block序号, 数据区已满返回-1
*/
uint64 sys_alloc_block()
{
    uint32 block_num = bitmap_alloc_block();
    if (block_num == (uint32)-1)
        return (uint64)-1;
    return block_num;
}

/*
    向data_bitmap释放1个block (测试data_bitmap_free)
    uint32 block_num (目标block序号)
    成功返回0
*/
uint64 sys_free_block()
{
    uint32 block_num;
    arg_uint32(0, &block_num);
    bitmap_free_block(block_num);
    return 0;
}

/*
    从inode_bitmap申请1个inode (测试inode_bitmap_alloc)
    返回inode序号, inode用完返回-1
*/
uint64 sys_alloc_inode()
{
    uint32 inode_num = bitmap_alloc_inode();
    if (inode_num == (uint32)-1)
        return (uint64)-1;
    return inode_num;
}

/*
    向inode_bitmap释放1个inode (测试inode_bitmap_free)
    uint32 inode_num (目标inode序号)
    成功返回0
*/
uint64 sys_free_inode()
{
    uint32 inode_num;
    arg_uint32(0, &inode_num);
    bitmap_free_inode(inode_num);
    return 0;
}

/*
    输出目标bitmap的状态
    uint32 choose_bitmap (0->data_bitmap 1->inode_bitmap)
    成功返回0, 失败返回-1
*/
uint64 sys_show_bitmap()
{
    uint32 choose_bitmap;
    arg_uint32(0, &choose_bitmap);
    if (choose_bitmap > 1)
        return (uint64)-1;
    bitmap_print(choose_bitmap == 0);
    return 0;
}

/*
    获取1个描述block的buffer (测试buffer_get)
    uint32 block_num 目标block的序号
    成功返回buffer地址, 失败返回-1
    (用户态拿到的只是一个不透明的句柄, 它不会也不应该解引用这个地址)
*/
uint64 sys_get_block()
{
    uint32 block_num;
    arg_uint32(0, &block_num);
    return (uint64)buffer_get(block_num);
}

/*
    释放1个描述block的buffer (测试buffer_put)
    uint64 addr_buf 即将被释放的buffer
    成功返回0, 句柄非法或当前进程没有持有它返回-1
*/
uint64 sys_put_block()
{
    uint64 addr_buf;
    arg_uint64(0, &addr_buf);
    buffer_t *buf = (buffer_t *)addr_buf;
    if (!buffer_check(buf))
        return (uint64)-1;
    buffer_put(buf);
    return 0;
}

/*
    将buf->data拷贝到用户空间 (测试buffer_read)
    uint64 addr_buf 使用的buffer
    uint64 addr_data 用户数据区 (copy dst)
    成功返回0
*/
uint64 sys_read_block()
{
    uint64 addr_buf, addr_data;
    arg_uint64(0, &addr_buf);
    arg_uint64(1, &addr_data);
    buffer_t *buf = (buffer_t *)addr_buf;
    if (!buffer_check(buf))
        return (uint64)-1;
    uvm_copyout(myproc()->mm->pgtbl, addr_data, (uint64)buf->data, BLOCK_SIZE);
    return 0;
}

/*
    将用户空间数据同步到内核空间, 并通过buffer写入block (测试buffer_write)
    uint64 addr_buf 使用的buffer
    uint64 addr_data 用户数据区 (copy src)
    成功返回0
*/
uint64 sys_write_block()
{
    uint64 addr_buf, addr_data;
    arg_uint64(0, &addr_buf);
    arg_uint64(1, &addr_data);
    buffer_t *buf = (buffer_t *)addr_buf;
    if (!buffer_check(buf))
        return (uint64)-1;
    uvm_copyin(myproc()->mm->pgtbl, (uint64)buf->data, addr_data, BLOCK_SIZE);
    buffer_write(buf);
    return 0;
}

/*
    输出buffer链表的状态
    成功返回0
*/
uint64 sys_show_buffer()
{
    buffer_print_info();
    return 0;
}

/*
    释放非活跃链表中buffer持有的物理内存资源
    uint32 buffer_count (希望释放的buffer数量)
    成功返回0
*/
uint64 sys_flush_buffer()
{
    uint32 buffer_count;
    arg_uint32(0, &buffer_count);
    buffer_freemem(buffer_count);
    return 0;
}

/*
    打印一个字符串 (lab7测试专用: 此时还没有标准输出文件)
    char *str
    成功返回0, 用户地址非法返回-1
*/
uint64 sys_print_str()
{
    char buf[STR_MAXLEN + 1];
    if (arg_str(0, buf, sizeof(buf)) < 0)
        return -1;
    printf("%s", buf);
    return 0;
}

/*
    获取内存统计信息
    memstat_t *addr
    成功返回0, 用户地址非法返回-1
*/
uint64 sys_memstat()
{
    uint64 addr;
    memstat_t st;
    arg_uint64(0, &addr);

    pmem_stat(&st.free_kernel_pages, &st.free_user_pages);
    pmem_total(&st.total_kernel_pages, &st.total_user_pages);
    st.cached_user_pages = pmem_cached();
    uvm_fault_stat(&st.cow_faults, &st.lazy_faults);
    return uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)&st, sizeof(st)) < 0 ? -1 : 0;
}

/*
    把刚创建的一对文件放进打开文件表, 两个fd写到用户地址addr (管道和伪终端共用)
    失败时两个文件都关闭
*/
static int install_pair(file_t *rf, file_t *wf, uint64 addr)
{
    /*
        fd一放进表里, 同一进程的其他线程就能关闭它。所以另外持有一个引用: 回滚时file结构不会被释放后
        又分给别人, "表里还是不是它"的判断才可靠; 只清理仍然指向这一对的表项, 已经被关掉的不再关第二次
    */
    file_dup(rf);
    file_dup(wf);
    uint32 fds[2];
    int ret = 0;
    fds[0] = alloc_fd(rf);
    fds[1] = fds[0] == (uint32)-1 ? (uint32)-1 : alloc_fd(wf);
    if (fds[0] == (uint32)-1)
        file_close(rf); /* 没能放进表: 放掉本该属于表项的引用 */
    if (fds[1] == (uint32)-1)
        file_close(wf);
    if (fds[0] == (uint32)-1 || fds[1] == (uint32)-1 ||
        uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)fds, sizeof(fds)) < 0) {
        close_fd_if(fds[0], rf);
        close_fd_if(fds[1], wf);
        ret = -1;
    }
    file_close(rf);
    file_close(wf);
    return ret;
}

/*
    创建管道
    uint32 fds[2] (用户地址: fds[0]是读端, fds[1]是写端)
    成功返回0, 失败返回-1
*/
uint64 sys_pipe()
{
    uint64 addr;
    arg_uint64(0, &addr);

    file_t *rf, *wf;
    if (pipe_alloc(&rf, &wf) < 0)
        return -1;
    return install_pair(rf, wf, addr);
}

/*
    创建一个伪终端 (Astra拓展十八)
    uint32 fds[2]: 主端, 从端
    成功返回0; 伪终端、文件或文件描述符用完返回-1
*/
uint64 sys_openpty()
{
    uint64 addr;
    arg_uint64(0, &addr);

    file_t *m = file_alloc(), *s = m != NULL ? file_alloc() : NULL;
    int idx;
    uint32 gen;
    if (s == NULL || pty_alloc(&idx, &gen) < 0) {
        if (m != NULL)
            file_free_unused(m);
        if (s != NULL)
            file_free_unused(s);
        return -1;
    }
    m->type = FILE_TYPE_PTY_MASTER;
    s->type = FILE_TYPE_PTY_SLAVE;
    m->pty = s->pty = idx;
    m->pty_gen = s->pty_gen = gen;
    m->readable = m->writbale = s->readable = s->writbale = true;
    return install_pair(m, s, addr);
}

/*
    终端的控制操作 (Astra拓展十八)
    uint32 fd: 伪终端的一端, 或者/dev/stdin等指向控制终端的设备文件
    uint32 cmd, uint32 arg
*/
uint64 sys_ttyctl()
{
    file_t *file;
    uint32 cmd, arg, gen;
    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    arg_uint32(1, &cmd);
    arg_uint32(2, &arg);

    int tty;
    bool master = file->type == FILE_TYPE_PTY_MASTER, slave = file->type == FILE_TYPE_PTY_SLAVE;
    if (master || slave) {
        tty = file->pty;
        gen = file->pty_gen;
    } else {
        if (file->type != FILE_TYPE_INODE)
            return -1;
        inode_lock(file->ip);
        bool std = file->ip->disk_info.type == INODE_TYPE_DIVICE && file->ip->disk_info.major >= INODE_MAJOR_STDIN &&
                   file->ip->disk_info.major <= INODE_MAJOR_STDERR;
        inode_unlock(file->ip);
        if (!std)
            return -1;
        tty = tty_current(&gen);
    }
    return tty_ctl(tty, gen, master, slave, (int)cmd, arg);
}

/*
    复制文件描述符, 并指定新的编号 (重定向的基础)
    uint32 old_fd
    uint32 new_fd (如果它已经打开, 先关闭它)
    成功返回new_fd, 失败返回-1
*/
uint64 sys_dup2()
{
    file_t *file;
    uint32 new_fd;

    if (arg_fd(0, NULL, &file) < 0)
        return -1;
    arg_uint32(1, &new_fd);
    if (new_fd >= N_OPEN_FILE_PER_PROC)
        return -1;

    files_t *f = myproc()->files;
    spinlock_acquire(&f->lk);
    if (f->open_file[new_fd] == file) {
        spinlock_release(&f->lk);
        return new_fd;
    }
    file_dup(file);
    file_t *old = f->open_file[new_fd];
    f->open_file[new_fd] = file;
    spinlock_release(&f->lk);
    if (old != NULL)
        file_close(old);
    return new_fd;
}

/*
    获取当前工作目录的绝对路径
    char *buf (用户缓冲区)
    uint32 len (缓冲区长度, 包括结尾的'\0')
    成功返回路径长度(不含'\0'), 失败(缓冲区太小/地址非法)返回-1
*/
uint64 sys_getcwd()
{
    char path[STR_MAXLEN + 1];
    uint64 addr;
    uint32 len;
    arg_uint64(0, &addr);
    arg_uint32(1, &len);

    inode_t *cwd = proc_cwd_get();
    uint32 offset = cwd != NULL ? inode_to_path(cwd, path, sizeof(path)) : (uint32)-1;
    if (cwd != NULL)
        inode_put(cwd);
    if (offset == (uint32)-1)
        return -1;
    uint32 path_len = strlen(path + offset);
    if (path_len + 1 > len)
        return -1;
    if (uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)(path + offset), path_len + 1) < 0)
        return -1;
    return path_len;
}

/*
    切换控制台模式
    uint32 raw (1: 原始模式, 内核不再做行编辑和回显, 字节直接交给read; 0: 恢复行模式)
    进程退出时如果控制台还处于它设置的原始模式, 内核会自动恢复行模式
*/
uint64 sys_consmode()
{
    uint32 raw;
    arg_uint32(0, &raw);
    cons_set_raw(raw != 0, myproc()->pid);
    return 0;
}

/*
    读取进程的调度统计信息
    uint32 pid (0表示调用者自己)
    schedstat_t *addr
    成功返回0, 进程不存在或地址非法返回-1
*/
uint64 sys_schedstat()
{
    uint32 pid;
    uint64 addr;
    arg_uint32(0, &pid);
    arg_uint64(1, &addr);
    return proc_schedstat((int)pid, addr);
}

/*
    设置基础优先级 (0最高, NLEVEL-1最低), 之后fork出的子进程继承它
    成功返回0, 级别越界返回-1
*/
uint64 sys_nice()
{
    uint32 level;
    arg_uint32(0, &level);
    if (level >= NLEVEL)
        return -1;
    sched_set_base_prio(myproc(), (int)level);
    return 0;
}

/*
    带超时地等待控制台输入
    uint32 ticks (最多等待的时钟滴答数, 0表示只查询)
    返回可读的字节数, 超时返回0
*/
uint64 sys_cons_wait()
{
    uint32 ticks;
    arg_uint32(0, &ticks);
    return cons_wait(ticks);
}

/* 把字符串复制到定长数组 (保证以'\0'结尾) */
static void copy_name(char *dst, const char *src, int size)
{
    int i = 0;
    for (; i < size - 1 && src[i]; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

/*
    获取系统信息
    utsname_t *addr
    成功返回0, 地址非法返回-1
*/
uint64 sys_uname()
{
    uint64 addr;
    utsname_t u;
    arg_uint64(0, &addr);

    memset(&u, 0, sizeof(u));
    copy_name(u.sysname, "Astra", sizeof(u.sysname));
    copy_name(u.nodename, "astra", sizeof(u.nodename));
    copy_name(u.release, "1.0-contest", sizeof(u.release));
    copy_name(u.version, "built " __DATE__ " " __TIME__, sizeof(u.version));
    copy_name(u.machine, "riscv64", sizeof(u.machine));
    u.ncpu = NCPU;
    return uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)&u, sizeof(u)) < 0 ? -1 : 0;
}

/*
    读取进程表中一个槽位的进程信息
    uint32 slot (0 ~ N_PROC-1)
    procinfo_t *addr (槽位空闲时pid为0)
    成功返回0, slot越界或地址非法返回-1
*/
uint64 sys_procinfo()
{
    uint32 slot;
    uint64 addr;
    arg_uint32(0, &slot);
    arg_uint64(1, &addr);
    return proc_info((int)slot, addr);
}

/*
    获取文件系统容量信息
    statfs_t *addr
    成功返回0, 地址非法或没有统计信息返回-1
*/
uint64 sys_statfs()
{
    extern super_block_t sb;
    uint64 addr;
    statfs_t st;
    arg_uint64(0, &addr);

    st.block_size = sb.block_size;
    st.total_blocks = sb.data_blocks;
    st.total_inodes = sb.total_inodes;
    if (!bitmap_free_count(&st.free_blocks, &st.free_inodes))
        return -1;
    return uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)&st, sizeof(st)) < 0 ? -1 : 0;
}

/*
    发送信号 (Astra拓展: 原来只能终止进程, 现在是信号机制的入口, 见proc/signal.c)
    int pid (>0单个进程, <0进程组-pid), int sig (0只检查目标是否存在)
    成功返回0, 目标不存在/已退出/是第一个进程/信号非法返回-1
*/
uint64 sys_kill()
{
    uint32 pid, sig;
    arg_uint32(0, &pid);
    arg_uint32(1, &sig);
    return proc_signal((int)pid, (int)sig) < 0 ? -1 : 0;
}

/* 开机以来的时钟滴答数 (1滴答约0.1秒) */
uint64 sys_uptime()
{
    return timer_get_ticks();
}

/*
    等待子进程退出
    int pid (-1表示任意子进程)
    uint32 *exit_state (可以为NULL)
    uint32 options (WAIT_NOHANG: 不阻塞)
    返回子进程pid; WAIT_NOHANG且子进程都还没退出时返回0; 没有符合条件的子进程返回-1
*/
uint64 sys_waitpid()
{
    uint32 pid, options;
    uint64 addr;
    arg_uint32(0, &pid);
    arg_uint64(1, &addr);
    arg_uint32(2, &options);
    return proc_waitpid((int)pid, addr, (options & WAIT_NOHANG) != 0, (options & WAIT_UNTRACED) != 0);
}

/*
    设置信号的处理方式 (Astra拓展, 见proc/signal.c)
    int sig, uint64 handler (SIG_DFL=0 / SIG_IGN=1 / 函数地址), uint64 restorer (用户库__sigreturn的地址)
    返回原来的处理方式; SIGKILL或非法信号返回-1
*/
uint64 sys_signal()
{
    uint32 sig;
    uint64 handler, restorer;
    arg_uint32(0, &sig);
    arg_uint64(1, &handler);
    arg_uint64(2, &restorer);
    return (uint64)signal_set_handler((int)sig, handler, restorer);
}

/* 信号处理函数返回: 从用户栈上的sigframe恢复现场, 返回值就是恢复出来的a0 */
uint64 sys_sigreturn()
{
    return signal_return();
}

/*
    设置进程组
    int pid (0表示自己), int pgid (0表示以pid为组号)
    只能设置自己或自己的子进程; 成功返回0, 失败返回-1
*/
uint64 sys_setpgid()
{
    uint32 pid, pgid;
    arg_uint32(0, &pid);
    arg_uint32(1, &pgid);
    return proc_setpgid((int)pid, (int)pgid) < 0 ? -1 : 0;
}

/* 设置控制台的前台进程组 (行模式下的Ctrl-C发给它); int pgid, 0表示没有前台进程组 */
uint64 sys_tcsetpgrp()
{
    uint32 pgid;
    arg_uint32(0, &pgid);
    if ((int)pgid < 0)
        return -1;
    cons_set_fg((int)pgid);
    return 0;
}

/*
    让文件系统的当前事务立即提交, 写完再返回 (Astra拓展九)
    不使用日志时每次修改都已经写盘, 直接返回
    成功返回0
*/
uint64 sys_sync()
{
    log_sync();
    return 0;
}

/*
    读取文件系统统计 (Astra拓展九)
    fsstat_t *st (用户地址)
    成功返回0, 地址非法返回-1
*/
uint64 sys_fsstat()
{
    uint64 addr;
    arg_uint64(0, &addr);
    fsstat_t st;
    log_get_stat(&st);
    if (uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)&st, sizeof(st)) < 0)
        return -1;
    return 0;
}

/*
    断电实验 (Astra拓展九): 再允许n次写盘, 之后停止一切写盘, 模拟断电
    uint32 n
    内核用CRASH=1构建时返回0, 否则不做任何事, 返回-1
*/
uint64 sys_crash()
{
    uint32 n;
    arg_uint32(0, &n);
    return (uint64)(int64)virtio_crash_arm((int)n);
}

/*
    触发一次内核panic, 检查停机与调用栈 (只在PANIC_TEST=1时编译, 编号的含义见lib/panic.c的panic_test)
    uint32 n
    编号不存在返回-1
*/
#ifdef PANIC_TEST
uint64 sys_panictest()
{
    uint32 n;
    arg_uint32(0, &n);
    return (uint64)(int64)panic_test((int)n);
}
#endif

/*---------------- 网络 (Astra拓展十五, 见net/net.c): 失败返回NET_E*错误码 ----------------*/

/* 给新的套接字分配文件描述符; 分配不到时关闭它 */
static uint64 sock_fd(file_t *file)
{
    uint32 fd = alloc_fd(file);
    if (fd == (uint32)-1) {
        file_close(file);
        return (uint64)NET_ENOSPC;
    }
    return fd;
}

/*
    创建套接字
    uint32 type (SOCK_ICMP、SOCK_UDP)
    成功返回文件描述符, 用close关闭
*/
uint64 sys_socket()
{
    uint32 type;
    arg_uint32(0, &type);
    file_t *file;
    int ret = net_open(type, &file);
    return ret < 0 ? (uint64)(int64)ret : sock_fd(file);
}

/*
    绑定本地端口 (用于UDP和TCP; 没有绑定的套接字使用创建时自动选好的端口)
    uint32 fd, uint32 port (0表示保留自动选好的)
    成功返回端口号; 端口被占用返回NET_EADDRINUSE
*/
uint64 sys_bind()
{
    file_t *file;
    uint32 port;
    arg_uint32(1, &port);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK || port > 0xffff)
        return (uint64)NET_EINVAL;
    return net_bind(file->sock, port);
}

/*
    发送一个报文 (TCP连接: 一段数据, 忽略to的内容, 等到全部放进发送缓冲区)
    uint32 fd, void *buf, uint32 len, netaddr_t *to
    返回发送的字节数; 成功不代表对方收到
*/
uint64 sys_sendto()
{
    file_t *file;
    uint64 buf, uaddr;
    uint32 len;
    netaddr_t to;
    arg_uint64(1, &buf);
    arg_uint32(2, &len);
    arg_uint64(3, &uaddr);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK ||
        uvm_copyin(myproc()->mm->pgtbl, (uint64)&to, uaddr, sizeof(to)) < 0)
        return (uint64)NET_EINVAL;
    return net_sendto(file->sock, len, buf, &to);
}

/*
    接收一个报文
    uint32 fd, void *buf, uint32 len, netaddr_t *from (可以为NULL), uint32 timeout (滴答数, 0表示一直等)
    返回报文的长度 (放不下的部分丢弃; TCP连接留到下一次, 对方不再发送时返回0); 超时返回NET_EAGAIN, 被信号打断返回NET_EINTR
*/
uint64 sys_recvfrom()
{
    file_t *file;
    uint64 buf, uaddr;
    uint32 len, timeout;
    netaddr_t from;
    arg_uint64(1, &buf);
    arg_uint32(2, &len);
    arg_uint64(3, &uaddr);
    arg_uint32(4, &timeout);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK)
        return (uint64)NET_EINVAL;
    int64 n = net_recvfrom(file->sock, len, buf, &from, timeout);
    if (n >= 0 && uaddr != 0 && uvm_copyout(myproc()->mm->pgtbl, uaddr, (uint64)&from, sizeof(from)) < 0)
        return (uint64)NET_EINVAL;
    return n;
}

/*
    建立TCP连接, 等到成功或失败才返回
    uint32 fd, netaddr_t *to, uint32 timeout (滴答数, 0表示一直等, 协议自己约30秒后放弃)
    成功返回0; 没有人监听返回NET_EREFUSED, 没有回应返回NET_ETIMEDOUT
    先到timeout时返回NET_EAGAIN, 连接仍在继续, 可以用同样的地址再次调用
*/
uint64 sys_connect()
{
    file_t *file;
    uint64 uaddr;
    uint32 timeout;
    netaddr_t to;
    arg_uint64(1, &uaddr);
    arg_uint32(2, &timeout);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK ||
        uvm_copyin(myproc()->mm->pgtbl, (uint64)&to, uaddr, sizeof(to)) < 0)
        return (uint64)NET_EINVAL;
    return net_connect(file->sock, &to, timeout);
}

/*
    开始在绑定的端口上接受TCP连接
    uint32 fd, uint32 backlog (最多有多少个连接等待accept)
*/
uint64 sys_listen()
{
    file_t *file;
    uint32 backlog;
    arg_uint32(1, &backlog);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK)
        return (uint64)NET_EINVAL;
    return net_listen(file->sock, backlog);
}

/*
    等待一个新连接, 返回它的文件描述符
    uint32 fd, netaddr_t *from (对方的地址, 可以为NULL), uint32 timeout (滴答数, 0表示一直等)
*/
uint64 sys_accept()
{
    file_t *file, *conn;
    uint64 uaddr;
    uint32 timeout;
    netaddr_t from;
    arg_uint64(1, &uaddr);
    arg_uint32(2, &timeout);
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK)
        return (uint64)NET_EINVAL;
    int ret = net_accept(file->sock, &from, timeout, &conn);
    if (ret < 0)
        return (uint64)(int64)ret;
    if (uaddr != 0 && uvm_copyout(myproc()->mm->pgtbl, uaddr, (uint64)&from, sizeof(from)) < 0) {
        file_close(conn);
        return (uint64)NET_EINVAL;
    }
    return sock_fd(conn);
}

/*
    不再发送: 对方读完已经发出的数据之后读到文件结尾; 仍然可以接收
    uint32 fd
*/
uint64 sys_shutdown()
{
    file_t *file;
    if (arg_fd(0, NULL, &file) < 0 || file->type != FILE_TYPE_SOCK)
        return (uint64)NET_EINVAL;
    return net_shutdown(file->sock);
}

/*
    网络配置、统计与ARP缓存
    netinfo_t *info (用户地址)
    成功返回0, 地址非法返回-1
*/
uint64 sys_netinfo()
{
    uint64 addr;
    arg_uint64(0, &addr);
    netinfo_t info;
    net_getinfo(&info);
    if (uvm_copyout(myproc()->mm->pgtbl, addr, (uint64)&info, sizeof(info)) < 0)
        return -1;
    return 0;
}
