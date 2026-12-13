/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab2 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 内核空间和用户空间的可分配物理页分开描述
static alloc_region_t kern_region, user_region;
static uint32 total_kern_pages, total_user_pages; // 初始化时的页数 (free命令显示总量)
static void *pmem_try_alloc(bool in_kernel, uint32 reserve);

/*
    用户物理页的引用计数 (写时复制fork会让多个页表共享同一个物理页)
    下标是页在用户区域内的序号, 由user_region.lk保护
    ref == 0: 空闲; ref >= 1: 被ref个页表映射
*/
#define MAX_USER_PAGES 40000
static uint16 page_ref[MAX_USER_PAGES];
static uint32 user_cached; // 借给磁盘缓冲区的用户页数, 由user_region.lk保护

static inline uint32 user_page_index(uint64 pa)
{
    return (uint32)((pa - user_region.begin) / PGSIZE);
}

// 物理内存的初始化
// 本质上就是填写kern_region和user_region, 包括基本数值和空闲链表
void pmem_init(void)
{
    kern_region.begin = (uint64)ALLOC_BEGIN;
    kern_region.end = (uint64)(ALLOC_BEGIN + KERN_PAGES * PGSIZE);
    kern_region.allocable = (uint32)(KERN_PAGES);
    spinlock_init(&(kern_region.lk) , (char *)"kern_region_lk");
    kern_region.list_head.next = (page_node_t *)kern_region.begin; // list_head 不作为第一个空闲页，list_head.next 才指向第一个空闲页

    page_node_t *ptr = kern_region.list_head.next; // 第一个空闲页的指针
    for (int i=1 ; i<(int)(kern_region.allocable) ; i++) {
        ptr->next = (page_node_t *)((uint8 *)ptr + PGSIZE);
        ptr = ptr->next;
    }
    ptr->next = NULL;

    user_region.begin = (uint64)(kern_region.end);
    user_region.end = (uint64)(ALLOC_END);
    user_region.allocable = (uint32)(((uint64)ALLOC_END - (uint64)ALLOC_BEGIN) / PGSIZE - kern_region.allocable);
    spinlock_init(&(user_region.lk) , (char *)"user_region_lk");
    assert(user_region.allocable <= MAX_USER_PAGES, "pmem_init: too many user pages");
    for (int i = 0; i < MAX_USER_PAGES; i++)
        page_ref[i] = 0;
    user_region.list_head.next = (page_node_t *)(user_region.begin);

    total_kern_pages = kern_region.allocable;
    total_user_pages = user_region.allocable;

    ptr = user_region.list_head.next;
    for (int i=1 ; i<(int)(user_region.allocable) ; i++) {
        ptr->next = (page_node_t *)((uint8 *)ptr + PGSIZE);
        ptr = ptr->next;
    }
    ptr->next = NULL;
}

/*
    向磁盘缓冲区回收页面 (Astra拓展十): 某个区域的页耗尽时, 先请磁盘缓冲区交还这个区域里一些不活跃的页面再重试。
    缓冲区里的这些页内容随时可以丢掉 (日志事务中的块被钉住, 不在不活跃链表里), 不应该因为它们而让fork、缺页失败:
    - 内核区: 缓冲区平时可以用到只剩BUFFER_KERN_RESERVE个空闲页为止;
    - 用户区: 内核页不够时缓冲区向用户区借页 (pmem_cache_alloc), 进程需要内存时收回。
    回收函数由文件系统注册 (mem模块不直接调用fs模块), 返回实际交还的页面数。
*/
#define RECLAIM_BATCH 32
static uint32 (*reclaim)(uint32 npages, bool in_kernel);

void pmem_set_reclaim(uint32 (*fn)(uint32 npages, bool in_kernel))
{
    reclaim = fn;
}

// 尝试返回一个可分配的清零后的物理页
// 如果区域内空闲页面数不超过reserve, 说明余量不足, 返回NULL (用于"可以失败"的场合, 例如磁盘缓冲)
void *pmem_alloc_reserve(bool in_kernel, uint32 reserve) // true : 从 kern_region 分配      false : 从 user_region 分配
{
    while (true) {
        void *page = pmem_try_alloc(in_kernel, reserve);
        /*
            只有reserve == 0的申请(页表、trapframe、用户页面等)才触发回收:
            磁盘缓冲区自己申请时持有缓冲区的锁, 不能回调回收函数 (它使用pmem_cache_alloc和非0的reserve)。
            回收到的页可能被另一个核抢走, 所以一直重试到分配成功或者没有可回收的页为止。
        */
        if (page != NULL || reserve != 0 || reclaim == NULL || reclaim(RECLAIM_BATCH, in_kernel) == 0)
            return page;
    }
}

static void *pmem_try_alloc(bool in_kernel, uint32 reserve)
{
    alloc_region_t *region = in_kernel ? &kern_region : &user_region;
    spinlock_acquire(&region->lk);  // 必须放在读取 *page 前，否则多个核会同时拿到同一个 page 地址
    page_node_t *page = region->list_head.next;
    if (page == NULL || region->allocable <= reserve) {
        spinlock_release(&region->lk);
        return NULL;
    }
    region->list_head.next = page->next;
    region->allocable --;
    if (!in_kernel)
        page_ref[user_page_index((uint64)page)] = 1;
    spinlock_release(&region->lk);
    memset((void *)page , (uint8)0 , (uint32)PGSIZE);
    return page;
}

/*
    磁盘缓冲区向用户区借一页 / 归还 (Astra拓展)
    只有空闲页多于reserve时才借出; 不触发回收 (调用者持有缓冲区的锁)。
    借出的页单独计数: 它们随时可以收回, pmem_stat仍把它们算作空闲。
*/
void *pmem_cache_alloc(uint32 reserve)
{
    spinlock_acquire(&user_region.lk);
    page_node_t *page = user_region.list_head.next;
    if (page == NULL || user_region.allocable <= reserve) {
        spinlock_release(&user_region.lk);
        return NULL;
    }
    user_region.list_head.next = page->next;
    user_region.allocable --;
    user_cached ++;
    page_ref[user_page_index((uint64)page)] = 1;
    spinlock_release(&user_region.lk);
    memset((void *)page , (uint8)0 , (uint32)PGSIZE);
    return page;
}

void pmem_cache_free(uint64 pa)
{
    spinlock_acquire(&user_region.lk);
    assert(pa >= user_region.begin && pa < user_region.end && page_ref[user_page_index(pa)] == 1, "pmem_cache_free: bad page");
    page_ref[user_page_index(pa)] = 0;
    ((page_node_t *)pa)->next = user_region.list_head.next;
    user_region.list_head.next = (page_node_t *)pa;
    user_region.allocable ++;
    user_cached --;
    spinlock_release(&user_region.lk);
}

/* 页面属于内核区还是用户区 (区域的边界初始化后不再变化, 不需要加锁) */
bool pmem_is_kernel_page(uint64 pa)
{
    return pa < user_region.begin;
}

uint32 pmem_cached(void)
{
    spinlock_acquire(&user_region.lk);
    uint32 n = user_cached;
    spinlock_release(&user_region.lk);
    return n;
}

// 尝试返回一个可分配的清零后的物理页
// 失败则panic锁死
void *pmem_alloc(bool in_kernel)
{
    void *page = pmem_alloc_reserve(in_kernel , 0);
    if (page == NULL)
        panic(in_kernel ? "Kernel Memory Exhausted" : "User Memory Exhausted");
    return page;
}

// 释放一个物理页
// 失败则panic锁死
void pmem_free(uint64 page, bool in_kernel)
{
    alloc_region_t *region = in_kernel ? &kern_region : &user_region;

    spinlock_acquire(&region->lk);

    // 用户页可能被多个页表共享: 只有最后一个使用者释放时才真正回收
    if (!in_kernel && page >= region->begin && page <= region->end - PGSIZE && (page - region->begin) % (uint64)PGSIZE == 0) {
        uint32 idx = user_page_index(page);
        if (page_ref[idx] == 0) {
            spinlock_release(&region->lk);
            assert(false , (char *)"Invalid Page Address");
            return;
        }
        if (--page_ref[idx] > 0) {
            spinlock_release(&region->lk);
            return;
        }

        // 引用计数已经能检测重复释放, 用户页直接头插回空闲链表 (O(1), 不需要像内核页那样按地址有序插入)
        ((page_node_t *)page)->next = region->list_head.next;
        region->list_head.next = (page_node_t *)page;
        region->allocable ++;
        spinlock_release(&region->lk);
        return;
    }

    page_node_t *ptr = region->list_head.next; // 起始页节点

    if (page < region->begin || page > region->end - PGSIZE || (page - region->begin) % (uint64)PGSIZE != 0 || (page_node_t *)page == ptr) { // 非法 page
        spinlock_release(&region->lk);
        assert(false , (char *)"Invalid Page Address");
        return;
    }
    
    if (ptr == NULL) { // 空闲链表初始为空
        region->list_head.next = (page_node_t *)page;
        region->list_head.next->next = NULL;
    }
    else if (page < (uint64)ptr) { // 作为头节点插入
        region->list_head.next = (page_node_t *)page;
        region->list_head.next->next = ptr;
    }
    else {
        while (ptr->next != NULL && (uint64)ptr->next <= page)
            ptr = ptr->next;

        if ((page_node_t *)page == ptr) {   // 链表中已有这个页，重复 release
            spinlock_release(&region->lk);
            assert(false , (char *)"Invalid Page Address");
            return;
        }

        if (ptr->next == NULL) { // 作为尾节点插入
            ptr->next = (page_node_t *)page;
            ptr->next->next = NULL;
        }
        else {
            page_node_t *ptr_tmp = ptr->next;
            ptr->next = (page_node_t *)page;
            ptr->next->next = ptr_tmp;
        }
    }

    region->allocable ++;
    spinlock_release(&region->lk);
}

// 获取可用内存信息: 内核空间和用户空间各自的空闲页面数 (借给磁盘缓冲区的用户页随时可以收回, 算作空闲)
void pmem_stat(uint32 *free_pages_in_kernel, uint32 *free_pages_in_user)
{
    spinlock_acquire(&kern_region.lk);
    *free_pages_in_kernel = kern_region.allocable;
    spinlock_release(&kern_region.lk);

    spinlock_acquire(&user_region.lk);
    *free_pages_in_user = user_region.allocable + user_cached;
    spinlock_release(&user_region.lk);
}

// 用户物理页的引用数+1 (写时复制fork时, 子进程的页表也映射了这个页)
void pmem_ref_inc(uint64 pa)
{
    spinlock_acquire(&user_region.lk);
    assert(pa >= user_region.begin && pa < user_region.end && page_ref[user_page_index(pa)] > 0, "pmem_ref_inc: bad page");
    page_ref[user_page_index(pa)]++;
    spinlock_release(&user_region.lk);
}

// 查询用户物理页当前的引用数
uint32 pmem_ref_get(uint64 pa)
{
    spinlock_acquire(&user_region.lk);
    assert(pa >= user_region.begin && pa < user_region.end, "pmem_ref_get: bad page");
    uint32 ref = page_ref[user_page_index(pa)];
    spinlock_release(&user_region.lk);
    return ref;
}

// 内核空间和用户空间的总页数
void pmem_total(uint32 *kernel_pages, uint32 *user_pages)
{
    *kernel_pages = total_kern_pages;
    *user_pages = total_user_pages;
}
