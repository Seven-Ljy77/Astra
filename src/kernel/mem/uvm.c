/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

/*--------------------part-1: 关于内核空间<->用户空间的数据传递--------------------*/

static int uvm_fault_locked(proc_t *p, uint64 va, bool write);

/*
    用户虚拟地址 -> 物理地址 (要求页面存在, 且用户态可访问, 并满足权限perm)
    非法返回0, 因为物理地址0不会出现在用户页表中
    用户程序可以传入任意指针, 所以这里必须返回错误而不是assert

    多线程 (Astra拓展十二): 同一地址空间的另一个线程可能同时munmap、brk收缩, 把这一页释放掉。
    所以在地址空间的锁内查页表, 并把页面的引用数+1 ("钉住"它), 调用者拷贝完以后用user_page_unpin放开;
    即使页面在拷贝期间被撤销映射, 物理页也要等到这里放开才真正回到空闲链表
*/
static uint64 user_page_pin(pgtbl_t pgtbl, uint64 va, int perm)
{
    if (va >= VA_MAX)
        return 0;
    proc_t *p = myproc();
    mm_t *mm = (p != NULL && p->mm != NULL && p->mm->pgtbl == pgtbl) ? p->mm : NULL; // exec正在构建的新页表还没有别人用
    if (mm != NULL)
        spinlock_acquire(&mm->lk);
    uint64 pa = 0;
    pte_t *pte = vm_getpte(pgtbl, va, false);
    if (pte == NULL || (*pte & (PTE_V | PTE_U | perm)) != (uint64)(PTE_V | PTE_U | perm)) {
        // 内核代表用户访问还没有分配的页面(懒分配)或者写时复制页面时, 同样要走缺页处理, 然后重试一次
        if (mm != NULL && uvm_fault_locked(p, va, (perm & PTE_W) != 0) == 0)
            pte = vm_getpte(pgtbl, va, false);
        else
            pte = NULL;
    }
    if (pte != NULL && (*pte & (PTE_V | PTE_U | perm)) == (uint64)(PTE_V | PTE_U | perm)) {
        pa = PTE_TO_PA(*pte);
        pmem_ref_inc(pa);
        pa += va % PGSIZE;
    }
    if (mm != NULL)
        spinlock_release(&mm->lk);
    return pa;
}

static void user_page_unpin(uint64 pa)
{
    pmem_free(pa - pa % PGSIZE, false); // 引用数-1; 如果页面已经被撤销映射, 这里才真正释放
}

// 用户态地址空间[src, src+len) 拷贝至 内核态地址空间[dst, dst+len)
// 注意: src dst 不一定是 page-aligned; 内核页表是对等映射, dst既是虚拟地址也是物理地址
// 成功返回0, 用户地址非法返回-1
int uvm_copyin(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 len)
{
    if (src + len < src || src + len > VA_MAX)
        return -1;

    uint32 moved = 0;
    while (moved < len) {
        // 剩余字节数 & 当页剩余字节数取小
        uint32 cur_move = MIN(len - moved, PGSIZE - (uint32)((src + moved) % PGSIZE));

        uint64 pa = user_page_pin(pgtbl, src + moved, PTE_R);
        if (pa == 0)
            return -1;

        memmove((void *)(dst + moved), (const void *)pa, cur_move);
        user_page_unpin(pa);
        moved += cur_move;
    }
    return 0;
}

// 内核态地址空间[src, src+len） 拷贝至 用户态地址空间[dst, dst+len)
// 注意: src dst 不一定是 page-aligned
// 成功返回0, 用户地址非法(包括不可写)返回-1
int uvm_copyout(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 len)
{
    if (dst + len < dst || dst + len > VA_MAX)
        return -1;

    uint32 moved = 0;
    while (moved < len) {
        uint32 cur_move = MIN(len - moved, PGSIZE - (uint32)((dst + moved) % PGSIZE));

        uint64 pa = user_page_pin(pgtbl, dst + moved, PTE_W);
        if (pa == 0)
            return -1;

        memmove((void *)pa, (const void *)(src + moved), cur_move);
        user_page_unpin(pa);
        moved += cur_move;
    }
    return 0;
}

// 用户态字符串拷贝到内核态
// 最多拷贝maxlen字节(含结尾的'\0'), 中途遇到'\0'则终止
// 成功返回0; 地址非法或字符串在maxlen字节内没有结束返回-1 (此时dst[maxlen-1]被置0)
int uvm_copyin_str(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 maxlen)
{
    if (maxlen == 0)
        return -1;

    uint32 moved = 0;
    while (moved < maxlen) {
        uint64 pa = user_page_pin(pgtbl, src + moved, PTE_R);
        if (pa == 0) {
            *((char *)dst) = '\0';
            return -1;
        }

        uint32 cur_max_move = MIN(maxlen - moved, PGSIZE - (uint32)((src + moved) % PGSIZE));
        for (uint32 i = 0; i < cur_max_move; i++) {
            char c = *((char *)pa + i);
            *((char *)(dst + moved)) = c;
            if (c == '\0') {
                user_page_unpin(pa);
                return 0;
            }
            moved++;
        }
        user_page_unpin(pa);
    }

    *((char *)(dst + maxlen - 1)) = '\0';
    return -1;
}

/*--------------------part-1.5: 缺页处理 (懒分配 + 写时复制)--------------------*/

// 统计信息 (用于测试和文档中的数据, sys_memstat读取)
static uint64 stat_cow_faults, stat_lazy_faults;

void uvm_fault_stat(uint64 *cow_faults, uint64 *lazy_faults)
{
    *cow_faults = __sync_fetch_and_add(&stat_cow_faults, 0);
    *lazy_faults = __sync_fetch_and_add(&stat_lazy_faults, 0);
}

/*
    写时复制: 打破页面共享, 让进程独占一个可写的页面
    如果自己是唯一的使用者(其他共享者已经复制走或者退出了), 直接把页面改成可写
    内存不足返回UVM_NOMEM
*/
static int cow_break(mm_t *mm, pte_t *pte)
{
    uint64 pa = PTE_TO_PA(*pte);

    if (pmem_ref_get(pa) == 1) {
        *pte = (*pte & ~(uint64)PTE_COW) | PTE_W; // 只是放宽权限: 其他核上旧的只读TLB项最多引起一次多余的缺页
        sfence_vma();
    } else {
        void *copy = pmem_alloc_reserve(false, 0);
        if (copy == NULL)
            return UVM_NOMEM;
        memmove(copy, (const void *)pa, PGSIZE);
        uint64 flags = (PTE_FLAGS(*pte) & ~(uint64)PTE_COW) | PTE_W;
        if (flags & PTE_X) // 代码和数据在同一段的程序 (例如/bin/gcc生成的): 新页面里也有代码
            icache_code_written(mm);
        *pte = PA_TO_PTE(copy) | flags;
        // 同一地址空间的其他线程可能还缓存着旧页面: 先让它们刷新TLB, 再放弃对共享页面的引用 (Astra拓展十二)
        mm_tlb_shootdown(mm);
        pmem_free(pa, false);
    }
    __sync_fetch_and_add(&stat_cow_faults, 1);
    return 0;
}

/*
    撤销用户区间[va, va+len)的映射并释放页面 (munmap、brk收缩)
    多线程 (Astra拓展十二): 其他核上同一地址空间的线程可能还缓存着这些映射, 如果马上把页面放回空闲链表,
    它们还能读写已经释放(甚至分配给别人)的页面。所以先撤销映射、让其他核刷新TLB, 再释放
    调用者持有mm->lk
*/
static void unmap_user(mm_t *mm, uint64 va, uint64 len)
{
    uint64 batch[32];
    int n = 0;
    for (uint64 a = va; a < va + len; a += PGSIZE) {
        pte_t *pte = vm_getpte(mm->pgtbl, a, false);
        if (pte == NULL || !(*pte & PTE_V))
            continue;
        batch[n++] = PTE_TO_PA(*pte);
        *pte = 0;
        if (n == 32) {
            mm_tlb_shootdown(mm);
            for (int i = 0; i < n; i++)
                pmem_free(batch[i], false);
            n = 0;
        }
    }
    mm_tlb_shootdown(mm);
    for (int i = 0; i < n; i++)
        pmem_free(batch[i], false);
}

// va是否落在进程的某个mmap区域内
static bool in_mmap_region(proc_t *p, uint64 va)
{
    for (mmap_region_t *r = p->mm->mmap; r != NULL; r = r->next) {
        if (va >= r->begin && va < r->begin + (uint64)r->npages * PGSIZE)
            return true;
    }
    return false;
}

/*
    处理进程p在用户地址va上的缺页 (write表示访问方式是不是写)
    1. 页面存在, 是写时复制页, 且访问方式是写: 复制页面 (cow_break)
    2. 页面不存在, 地址落在合法区域(堆/mmap区/栈增长范围): 分配一个清零的页面 (懒分配)
    其他情况(访问了没有映射的地址, 或者写了只读页)都是非法访问
    成功返回0, 非法访问返回-1, 内存不足(用户页或者页表需要的内核页耗尽)返回UVM_NOMEM
*/
int uvm_fault(proc_t *p, uint64 va, bool write)
{
    spinlock_acquire(&p->mm->lk); // 同一地址空间的线程可能同时缺页、brk、mmap (Astra拓展十二)
    int ret = uvm_fault_locked(p, va, write);
    spinlock_release(&p->mm->lk);
    return ret;
}

/* uvm_fault的主体, 调用者持有p->mm->lk */
static int uvm_fault_locked(proc_t *p, uint64 va, bool write)
{
    if (va >= USTACK_TOP || va < USER_BASE) /* trampoline、trapframe槽位不是用户可以访问的区域 */
        return -1;
    uint64 base = va - va % PGSIZE;

    pte_t *pte = vm_getpte(p->mm->pgtbl, base, false);
    if (pte != NULL && (*pte & PTE_V)) {
        if (write && (*pte & PTE_U) && (*pte & PTE_COW))
            return cow_break(p->mm, pte);
        /*
            多余的缺页 (Astra拓展十二): 同一地址空间的另一个线程刚刚处理了这一页 (懒分配、打破写时复制),
            这个核的TLB里还是旧的项。页表已经允许这次访问, 刷新本核的TLB, 重新执行即可
        */
        if ((*pte & PTE_U) && (*pte & (write ? PTE_W : PTE_R))) {
            sfence_vma();
            return 0;
        }
        return -1;
    }

    // 栈向下增长 (可能一次需要增长多个页面)
    if (va >= MMAP_END && va < USTACK_TOP - PGSIZE * p->mm->ustack_npage) {
        uint64 n = uvm_ustack_grow(p->mm->pgtbl, p->mm->ustack_npage, va);
        if (n == (uint64)-1)
            return UVM_NOMEM; /* 地址范围已经检查过, 失败只可能是内存不足 */
        p->mm->ustack_npage = n;
        __sync_fetch_and_add(&stat_lazy_faults, 1);
        return 0;
    }

    if (va < p->mm->heap_top || in_mmap_region(p, va)) {
        void *page = pmem_alloc_reserve(false, 0);
        if (page == NULL)
            return UVM_NOMEM;
        if (vm_mappages(p->mm->pgtbl, base, (uint64)page, PGSIZE, PTE_R | PTE_W | PTE_U) < 0) {
            pmem_free((uint64)page, false); /* 页表页申请不到 */
            return UVM_NOMEM;
        }
        __sync_fetch_and_add(&stat_lazy_faults, 1);
        return 0;
    }

    return -1;
}

/*--------------------part-2: mmap_region相关--------------------*/

// 打印以mmap为首的mmap链
// for debug
void uvm_show_mmaplist(mmap_region_t *mmap)
{
    mmap_region_t *tmp = mmap;
    printf("\nalloced mmap_space:\n");
    if (tmp == NULL)
        printf("empty\n");
    while (tmp != NULL)
    {
        printf("alloced mmap_region: %p ~ %p\n", tmp->begin, tmp->begin + tmp->npages * PGSIZE);
        tmp = tmp->next;
    }
}

// 两个 mmap_region 区域合并
// 注意: 保留一个 释放一个 不操作 next 指针
// 由uvm_mmap调用
static void mmap_merge(mmap_region_t *mmap_1, mmap_region_t *mmap_2, bool keep_mmap_1)
{
    // 确保有效和紧临
    assert(mmap_1 != NULL && mmap_2 != NULL, "mmap_merge: NULL");
    assert(mmap_1->begin + mmap_1->npages * PGSIZE == mmap_2->begin, "mmap_merge: check fail");

    // merge
    if (keep_mmap_1)
    {
        mmap_1->npages += mmap_2->npages;
        mmap_region_free(mmap_2);
    }
    else
    {
        mmap_2->begin -= mmap_1->npages * PGSIZE;
        mmap_2->npages += mmap_1->npages;
        mmap_region_free(mmap_1);
    }
}

// 寻找一块足够大的区域(len), 作为 mmap_region
// 由uvm_mmap调用(处理begin==0的情况)
// 成功返回begin, 失败返回0
static uint64 uvm_mmap_find(mmap_region_t *head_mmap, uint64 len, mmap_region_t **p_last_mmap, mmap_region_t **p_tmp_mmap)
{
    if (head_mmap == NULL) {
        if (len > MMAP_END - MMAP_BEGIN)
            return 0;
        *p_last_mmap = NULL;
        *p_tmp_mmap = NULL;
        return MMAP_BEGIN;
    }

    if (head_mmap->begin - MMAP_BEGIN >= len) {
        *p_last_mmap = NULL;
        *p_tmp_mmap = head_mmap;
        return MMAP_BEGIN;
    }

    mmap_region_t *cur = head_mmap;
    while( cur->next != NULL && cur->next->begin - (cur->begin + cur->npages * PGSIZE) < len )
        cur = cur->next;

    if (cur->next == NULL) {
        if (MMAP_END - (cur->begin + cur->npages * PGSIZE) >= len) {
            *p_last_mmap = cur;
            *p_tmp_mmap = NULL;
            return (cur->begin + cur->npages * PGSIZE);
        }
        return 0;
    }

    *p_last_mmap = cur;
    *p_tmp_mmap = cur->next;
    return (cur->begin + cur->npages * PGSIZE);
}

// 在用户页表和进程mmap链里新增mmap区域 [begin, begin + npages * PGSIZE)
// 调用者保证begin是page-aligned的, 页面权限为perm
// 注意: 如果start==0, 意味着需要内核自主找一块足够大的空间
// 失败则返回 -1
static uint64 uvm_mmap_locked(uint64 begin, uint32 npages, int perm);
static uint64 uvm_munmap_locked(uint64 begin, uint32 npages);

/* mmap / munmap: 在地址空间的锁内修改mmap链表与页表 (同一进程的线程可能同时调用, Astra拓展十二) */
uint64 uvm_mmap(uint64 begin, uint32 npages, int perm)
{
    mm_t *mm = myproc()->mm;
    spinlock_acquire(&mm->lk);
    uint64 r = uvm_mmap_locked(begin, npages, perm);
    spinlock_release(&mm->lk);
    return r;
}

uint64 uvm_munmap(uint64 begin, uint32 npages)
{
    mm_t *mm = myproc()->mm;
    spinlock_acquire(&mm->lk);
    uint64 r = uvm_munmap_locked(begin, npages);
    spinlock_release(&mm->lk);
    return r;
}

static uint64 uvm_mmap_locked(uint64 begin, uint32 npages, int perm)
{
    proc_t *proc = myproc();

    // 懒分配不会马上占用物理页, 但申请的页数超过全部空闲页时一定无法满足, 提前拒绝
    uint32 free_kernel_pages, free_user_pages;
    pmem_stat(&free_kernel_pages, &free_user_pages);
    if (npages > free_user_pages)
        return -1;

    mmap_region_t *mmap_region = mmap_region_alloc();
    if (mmap_region == NULL)
        return (uint64)-1;
    mmap_region_t *prev = NULL;
    mmap_region_t *next = NULL;

    if (begin != 0) { // 固定地址
        if (proc->mm->mmap == NULL) { // 初始 mmap 链表为空
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            mmap_region->next = NULL;
            proc->mm->mmap = mmap_region;
        } else { // 初始 mmap 链表不为空
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            if (mmap_region->begin <= proc->mm->mmap->begin) { // 头插
                if (mmap_region->begin + mmap_region->npages * PGSIZE > proc->mm->mmap->begin){
                    mmap_region_free(mmap_region);
                    return -1;
                }

                mmap_region->next = proc->mm->mmap;
                proc->mm->mmap = mmap_region;

                if (mmap_region->begin + mmap_region->npages * PGSIZE == mmap_region->next->begin) {
                    mmap_region_t *right = mmap_region->next;
                    mmap_region->next = mmap_region->next->next;
                    mmap_merge(mmap_region , right , true);
                }
            } else { // 非头插
                mmap_region_t *cur = proc->mm->mmap;
                while (cur->next != NULL && cur->next->begin < begin)
                    cur = cur->next;
                
                if (cur->begin + cur->npages * PGSIZE > begin){
                    mmap_region_free(mmap_region);
                    return -1;
                }

                if (cur->next == NULL) {
                    if (mmap_region->begin + mmap_region->npages * PGSIZE > MMAP_END){
                        mmap_region_free(mmap_region);
                        return -1;
                    }
                }
                else {
                    if (mmap_region->begin + mmap_region->npages * PGSIZE > cur->next->begin){
                        mmap_region_free(mmap_region);
                        return -1;
                    }
                }

                mmap_region->next = cur->next;
                cur->next = mmap_region;

                if (cur->begin + cur->npages * PGSIZE == mmap_region->begin) {
                    cur->next = mmap_region->next;
                    mmap_merge(cur , mmap_region , true);
                    mmap_region = cur;
                }

                if (mmap_region->next != NULL && mmap_region->begin + mmap_region->npages * PGSIZE == mmap_region->next->begin) {
                    mmap_region_t *right = mmap_region->next;
                    mmap_region->next = mmap_region->next->next;
                    mmap_merge(mmap_region , right , true);
                }
            }
        }
    } else {
        begin = uvm_mmap_find(proc->mm->mmap , PGSIZE * npages , &prev , &next);
        if (begin == 0){
            mmap_region_free(mmap_region);
            return -1;
        }
        if (proc->mm->mmap == NULL) {
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            mmap_region->next = NULL;
            proc->mm->mmap = mmap_region;
        } else {
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            if (prev == NULL) {
                mmap_region->next = proc->mm->mmap;
                proc->mm->mmap = mmap_region;
                
                if (mmap_region->begin + mmap_region->npages * PGSIZE == mmap_region->next->begin) {
                    mmap_region_t *right = mmap_region->next;
                    mmap_region->next = mmap_region->next->next;
                    mmap_merge(mmap_region , right , true);
                }
            } else {
                prev->next = mmap_region;
                mmap_region->next = next;
                
                if (prev->begin + prev->npages * PGSIZE == mmap_region->begin) {
                    prev->next = mmap_region->next;
                    mmap_merge(prev , mmap_region , true);
                    mmap_region = prev;
                }
                if (next != NULL && mmap_region->begin + mmap_region->npages * PGSIZE == mmap_region->next->begin) {
                    mmap_region_t *right = mmap_region->next;
                    mmap_region->next = mmap_region->next->next;
                    mmap_merge(mmap_region , right , true);
                }
            }
        }
    }

    // 物理页面不在这里分配: 第一次访问时由缺页处理(uvm_fault)按需分配 (懒分配)

    return begin;
}

// 在用户页表和进程mmap链里释放mmap区域 [begin, begin + npages * PGSIZE)
// 失败则返回 -1
static uint64 uvm_munmap_locked(uint64 begin, uint32 npages)
{
    if (npages == 0 || begin % PGSIZE != 0)
        return (uint64)-1;
    if (begin < MMAP_BEGIN || begin >= MMAP_END)
        return (uint64)-1;
    uint64 len = (uint64)npages * PGSIZE;
    if (len > MMAP_END - begin)
        return (uint64)-1;

    proc_t *proc = myproc();

    // -------------------------------------------------------------------------------
    // 检测是否有空洞或链表覆盖不完全
    uint64 end = begin + len;
    uint64 covered = begin;
    mmap_region_t *region = proc->mm->mmap;

    while (covered < end && region != NULL) {
        uint64 region_end = region->begin + (uint64)region->npages * PGSIZE;

        if (region_end > covered) {
            if (region->begin > covered)
                return (uint64)-1;  // 中间有空洞

            covered = region_end;
        }

        region = region->next;
    }

    if (covered < end)
        return (uint64)-1;  // 链表走完，仍有部分没覆盖
    // -------------------------------------------------------------------------------

    mmap_region_t *ancestor = NULL; // 记录上一个节点
    mmap_region_t *ptr = proc->mm->mmap;

    while (ptr != NULL && npages != 0) {
        if (ptr->begin == begin && ptr->npages == npages) { // 整段重合
            if (ancestor == NULL)
                proc->mm->mmap = ptr->next;
            else
                ancestor->next = ptr->next;
            unmap_user(proc->mm , ptr->begin , ptr->npages * PGSIZE );
            mmap_region_free(ptr);

            begin = begin + npages * PGSIZE;
            npages -= npages;
            if (ancestor == NULL)
                ptr = proc->mm->mmap;
            else
                ptr = ancestor->next;
        } else if (ptr->begin == begin && ptr->npages > npages) { // 左对齐，整段包裹
            unmap_user(proc->mm , ptr->begin , npages * PGSIZE );
            ptr->begin += npages * PGSIZE;
            ptr->npages -= npages;
            begin += npages * PGSIZE;
            npages -= npages;
            ancestor = ptr;
            ptr = ptr->next;
        } else if (ptr->begin == begin && ptr->npages < npages) { // 左对齐，未包裹
            if (ancestor == NULL)
                proc->mm->mmap = ptr->next;
            else
                ancestor->next = ptr->next;
            unmap_user(proc->mm , ptr->begin , ptr->npages * PGSIZE );
            begin = begin + ptr->npages * PGSIZE;
            npages -= ptr->npages;
            mmap_region_free(ptr);

            if (ancestor == NULL)
                ptr = proc->mm->mmap;
            else
                ptr = ancestor->next;
        } else if (ptr->begin < begin && ptr->begin + ptr->npages * PGSIZE <= begin + npages * PGSIZE) {
            if (begin >= ptr->begin + ptr->npages * PGSIZE) { // 没有交集
                ancestor = ptr;
                ptr = ptr->next;
                continue;
            }

            unmap_user(proc->mm , begin , ptr->begin + ptr->npages * PGSIZE - begin); // 只释放 ptr 的后半段
            uint32 page_removed = (ptr->begin + ptr->npages * PGSIZE - begin) / PGSIZE;
            ptr->npages -= page_removed;
            npages -= page_removed;
            begin += page_removed * PGSIZE;
            ancestor = ptr;
            ptr = ptr->next;
        } else if (ptr->begin < begin && ptr->begin + ptr->npages * PGSIZE > begin + npages * PGSIZE) {
            mmap_region_t *new_ptr = mmap_region_alloc();
            if (new_ptr == NULL)
                return (uint64)-1;
            uint64 remove_start = begin;
            uint64 remove_end = begin + npages * PGSIZE;
            new_ptr->begin = remove_end;
            new_ptr->npages = (ptr->begin + ptr->npages * PGSIZE - remove_end) / PGSIZE;
            ptr->npages = (remove_start - ptr->begin) / PGSIZE;
            unmap_user(proc->mm , remove_start , remove_end - remove_start );
            new_ptr->next = ptr->next;
            ptr->next = new_ptr;
            ptr = new_ptr;
            begin += npages * PGSIZE;
            npages -= npages;
        } else // 只剩下 ptr->begin > begin 的情况，如果出现这种情况会出现空洞
            return (uint64)-1;
    }
    if (npages == 0)
        return 0;
    else
        return -1;
}

/*------------------part-3: 用户空间heap和stack管理相关------------------*/

// 用户堆空间增加, 返回新的堆顶地址 (注意栈顶最大值限制)
// flag是新页面的权限(PTE_R/PTE_W/PTE_X的组合), 内部会自动加上PTE_U
uint64 uvm_heap_grow(pgtbl_t pgtbl, uint64 cur_heap_top, uint32 len, int flag)
{
    if (cur_heap_top + len > MMAP_BEGIN)
        return -1;
    
    uint64 start_va = cur_heap_top % PGSIZE == 0 ? cur_heap_top : cur_heap_top / PGSIZE * PGSIZE; // 向下对齐
    uint64 end_va = (cur_heap_top + len) % PGSIZE == 0 ? (cur_heap_top + len) : ((cur_heap_top + len) / PGSIZE + 1) * PGSIZE; // 向上对齐

    for (uint64 pte = start_va ; pte < end_va ; pte += PGSIZE) {
        pte_t *tmp = vm_getpte(pgtbl , (uint64)pte , false);
        bool mapped = tmp != NULL && (*tmp & PTE_V) != 0;

        if (!mapped) {
            void *pa = pmem_alloc_reserve(false , 0);
            if (pa != NULL && vm_mappages(pgtbl , pte , (uint64)pa , PGSIZE , flag | PTE_U) < 0) {
                pmem_free((uint64)pa , false); // 页表页申请不到, 与用户页耗尽一样处理
                pa = NULL;
            }
            if (pa == NULL) { // 用户物理内存或者页表需要的内核页耗尽: 撤销本次新增的页面, 堆保持原样
                uint64 undo_begin = start_va;
                if (cur_heap_top % PGSIZE != 0) // 堆顶所在页原本就已映射, 不属于本次新增
                    undo_begin += PGSIZE;
                if (undo_begin < pte)
                    vm_unmappages(pgtbl , undo_begin , pte - undo_begin , true);
                return -1;
            }
        }
    }

    return cur_heap_top + len;
}

// 用户堆空间减少, 返回新的堆顶地址
uint64 uvm_heap_ungrow(mm_t *mm, uint64 cur_heap_top, uint32 len)
{
    if (cur_heap_top - len < 0x2000)
        return -1;

    uint64 unnecessary_va = (cur_heap_top - len) % PGSIZE == 0 ? cur_heap_top - len : ((cur_heap_top - len) / PGSIZE + 1) * PGSIZE;

    if (unnecessary_va >= cur_heap_top) // 页内收缩
        return cur_heap_top - len;

    unmap_user(mm , unnecessary_va , cur_heap_top - unnecessary_va);
        
    return cur_heap_top - len;
}

// 处理函数栈增长导致的page fault事件
// 成功返回new_ustack_npage，失败返回-1
// 内存不足时撤销本次新增的页面, 栈保持原样 (原来没有撤销, 下一次增长会映射到已有映射的页上而触发assert)
uint64 uvm_ustack_grow(pgtbl_t pgtbl, uint64 old_ustack_npage, uint64 fault_addr)
{
    if (fault_addr < MMAP_END || fault_addr >= USTACK_TOP - PGSIZE * old_ustack_npage)
        return -1;

    uint64 new_ustack_npage = old_ustack_npage;
    while (USTACK_TOP - PGSIZE * new_ustack_npage > fault_addr) {
        void *new_page = pmem_alloc_reserve(false , 0);
        if (new_page != NULL &&
            vm_mappages(pgtbl , USTACK_TOP - PGSIZE * new_ustack_npage - PGSIZE , (uint64)new_page , PGSIZE , PTE_R | PTE_W | PTE_U) < 0) {
            pmem_free((uint64)new_page , false);
            new_page = NULL;
        }
        if (new_page == NULL) {
            if (new_ustack_npage > old_ustack_npage)
                vm_unmappages(pgtbl , USTACK_TOP - PGSIZE * new_ustack_npage ,
                              PGSIZE * (new_ustack_npage - old_ustack_npage) , true);
            return -1;
        }
        new_ustack_npage ++;
    }

    return new_ustack_npage;
}

/*----------------------part-4: 用户页表管理相关----------------------*/

// 递归释放 页表占用的物理页 和 页表管理的物理页
// ps: 顶级页表level = 3
static void destroy_pgtbl(pgtbl_t pgtbl, uint32 level)
{
    for (int i = 0; i < 512; i++) {
        pte_t pte = pgtbl[i];
        if ((pte & PTE_V) == 0) // 无效项
            continue;
        
        if (level != 1)
            destroy_pgtbl((pgtbl_t)PTE_TO_PA(pte) , level - 1);
        else 
            pmem_free(PTE_TO_PA(pte) , false);
    }
    pmem_free((uint64)pgtbl , true);
}

// 页表销毁
void uvm_destroy_pgtbl(pgtbl_t pgtbl)
{
    // trapframe槽位与trampoline都只撤销映射, 不释放物理页: trapframe由各线程自己释放, trampoline所有进程共用
    vm_unmappages(pgtbl, TRAPFRAME_AT(MAX_THREADS - 1), MAX_THREADS * PGSIZE, false);
    vm_unmappages(pgtbl, TRAMPOLINE, PGSIZE, false);
    destroy_pgtbl(pgtbl, 3);
}

/*
    连续虚拟空间的共享 (写时复制)
    old中已经映射的每个页面都不复制, 而是让new映射同一个物理页, 引用数+1:
    - 原本可写的页面: old和new的PTE都去掉PTE_W, 并标记PTE_COW, 任何一方第一次写入时才复制 (见uvm_fault)
    - 只读页面(代码段)和已经是COW的页面: 直接共享
    - 还没有分配的页面(懒分配): 跳过, 子进程第一次访问时同样会按需分配
    成功返回0; 内存不足返回-1, 已经建立的映射留在new里, 由调用者销毁new (引用数随之恢复)
*/
static int copy_range(pgtbl_t old, pgtbl_t new, uint64 begin, uint64 end)
{
    for (uint64 va = begin; va < end; va += PGSIZE)
    {
        pte_t *pte = vm_getpte(old, va, false);
        if (pte == NULL || !(*pte & PTE_V))
            continue;

        uint64 pa = PTE_TO_PA(*pte);
#ifdef EAGER_FORK
        // 对照实验: 回到基础版本的做法, fork时立即复制每一个页面 (make run EAGER_FORK=1)
        void *copy = pmem_alloc_reserve(false, 0);
        if (copy == NULL)
            return -1;
        memmove(copy, (const void *)pa, PGSIZE);
        if (*pte & PTE_X)
            icache_code_written(NULL);
        if (vm_mappages(new, va, (uint64)copy, PGSIZE, (int)(PTE_FLAGS(*pte) & (PTE_R | PTE_W | PTE_X | PTE_U))) < 0) {
            pmem_free((uint64)copy, false);
            return -1;
        }
        continue;
#endif
        if (*pte & PTE_W)
            *pte = (*pte & ~(uint64)PTE_W) | PTE_COW;
        uint64 flags = PTE_FLAGS(*pte);

        pmem_ref_inc(pa);
        if (vm_mappages(new, va, pa, PGSIZE, (int)(flags & (PTE_R | PTE_W | PTE_X | PTE_U))) < 0) {
            pmem_free(pa, false); /* 放弃刚加上的引用; old里已经改成COW的PTE不受影响, 写入时cow_break会发现只有一个使用者 */
            return -1;
        }
        *vm_getpte(new, va, false) |= (flags & PTE_COW);
    }
    return 0;
}

// 拷贝页表 (拷贝并不包括 trapframe 和 trampoline)
// 拷贝的页表管理的物理页是原来页表的复制品
// 拷贝页表采用写时复制: 只复制页表本身, 数据页面由父子进程共享 (见copy_range)
// 成功返回0; 内存不足返回-1, 调用者负责销毁new
int uvm_copy_pgtbl(pgtbl_t old, pgtbl_t new, uint64 heap_top, uint64 ustack_npage, mmap_region_t *mmap)
{
    int ret = copy_range(old , new , USER_BASE , heap_top % PGSIZE == 0 ? heap_top : (heap_top / PGSIZE + 1) * PGSIZE);
    if (ret == 0)
        ret = copy_range(old , new , USTACK_TOP - ustack_npage * PGSIZE , USTACK_TOP);

    for (mmap_region_t *ptr = mmap; ptr != NULL && ret == 0; ptr = ptr->next)
        ret = copy_range(old , new , ptr->begin , ptr->begin + (uint64)ptr->npages * PGSIZE);

    sfence_vma(); // old里的PTE被去掉了写权限, 本核的TLB必须刷新 (失败时也可能已经改了一部分)
    return ret;
}
