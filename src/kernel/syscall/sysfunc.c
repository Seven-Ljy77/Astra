#include "mod.h"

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
        new_heap_top = uvm_heap_grow(proc->pgtbl , proc->heap_top , heap_top_delta_uint32);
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
    打印一个字符串
    char *str
    成功返回0
*/
uint64 sys_print_str()
{
    char buf[128];
    arg_str(0, buf, sizeof(buf));
    printf("%s" , buf);
    return 0;
}

/*
    打印一个32位整数
    int num
    成功返回0
*/
uint64 sys_print_int()
{
    uint32 num ;
    arg_uint32(0 , &num);
    printf("%d" , num);
    return 0;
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
    uvm_copyout(myproc()->pgtbl, addr_data, (uint64)buf->data, BLOCK_SIZE);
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
    uvm_copyin(myproc()->pgtbl, (uint64)buf->data, addr_data, BLOCK_SIZE);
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
