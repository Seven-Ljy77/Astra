#include "mod.h"

/*--------------------part-1: 关于内核空间<->用户空间的数据传递--------------------*/

/*
    用户虚拟地址 -> 物理地址 (要求页面存在, 且用户态可访问, 并满足权限perm)
    非法返回0, 因为物理地址0不会出现在用户页表中
    用户程序可以传入任意指针, 所以这里必须返回错误而不是assert
*/
static uint64 user_va_to_pa(pgtbl_t pgtbl, uint64 va, int perm)
{
    if (va >= VA_MAX)
        return 0;
    pte_t *pte = vm_getpte(pgtbl, va, false);
    if (pte == NULL || (*pte & (PTE_V | PTE_U | perm)) != (uint64)(PTE_V | PTE_U | perm))
        return 0;
    return PTE_TO_PA(*pte) + va % PGSIZE;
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

        uint64 pa = user_va_to_pa(pgtbl, src + moved, PTE_R);
        if (pa == 0)
            return -1;

        memmove((void *)(dst + moved), (const void *)pa, cur_move);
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

        uint64 pa = user_va_to_pa(pgtbl, dst + moved, PTE_W);
        if (pa == 0)
            return -1;

        memmove((void *)pa, (const void *)(src + moved), cur_move);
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
        uint64 pa = user_va_to_pa(pgtbl, src + moved, PTE_R);
        if (pa == 0) {
            *((char *)dst) = '\0';
            return -1;
        }

        uint32 cur_max_move = MIN(maxlen - moved, PGSIZE - (uint32)((src + moved) % PGSIZE));
        for (uint32 i = 0; i < cur_max_move; i++) {
            char c = *((char *)pa + i);
            *((char *)(dst + moved)) = c;
            if (c == '\0')
                return 0;
            moved++;
        }
    }

    *((char *)(dst + maxlen - 1)) = '\0';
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
uint64 uvm_mmap(uint64 begin, uint32 npages, int perm)
{
    proc_t *proc = myproc();
    mmap_region_t *mmap_region = mmap_region_alloc();
    if (mmap_region == NULL)
        return (uint64)-1;
    mmap_region_t *prev = NULL;
    mmap_region_t *next = NULL;

    if (begin != 0) { // 固定地址
        if (proc->mmap == NULL) { // 初始 mmap 链表为空
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            mmap_region->next = NULL;
            proc->mmap = mmap_region;
        } else { // 初始 mmap 链表不为空
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            if (mmap_region->begin <= proc->mmap->begin) { // 头插
                if (mmap_region->begin + mmap_region->npages * PGSIZE > proc->mmap->begin){
                    mmap_region_free(mmap_region);
                    return -1;
                }

                mmap_region->next = proc->mmap;
                proc->mmap = mmap_region;

                if (mmap_region->begin + mmap_region->npages * PGSIZE == mmap_region->next->begin) {
                    mmap_region_t *right = mmap_region->next;
                    mmap_region->next = mmap_region->next->next;
                    mmap_merge(mmap_region , right , true);
                }
            } else { // 非头插
                mmap_region_t *cur = proc->mmap;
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
        begin = uvm_mmap_find(proc->mmap , PGSIZE * npages , &prev , &next);
        if (begin == 0){
            mmap_region_free(mmap_region);
            return -1;
        }
        if (proc->mmap == NULL) {
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            mmap_region->next = NULL;
            proc->mmap = mmap_region;
        } else {
            mmap_region->begin = begin;
            mmap_region->npages = npages;

            if (prev == NULL) {
                mmap_region->next = proc->mmap;
                proc->mmap = mmap_region;
                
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

    for(int i=0 ; i<npages ; i++) {
        void *pa = pmem_alloc_reserve(false , 0);
        if (pa == NULL) { // 用户物理内存耗尽: 撤销整个映射(包括已经映射的部分页面)
            uvm_munmap(begin , npages);
            return -1;
        }
        vm_mappages(proc->pgtbl , begin + i * PGSIZE , (uint64)pa , PGSIZE , perm);
    }

    return begin;
}

// 在用户页表和进程mmap链里释放mmap区域 [begin, begin + npages * PGSIZE)
// 失败则返回 -1
uint64 uvm_munmap(uint64 begin, uint32 npages)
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
    mmap_region_t *region = proc->mmap;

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
    mmap_region_t *ptr = proc->mmap;

    while (ptr != NULL && npages != 0) {
        if (ptr->begin == begin && ptr->npages == npages) { // 整段重合
            if (ancestor == NULL)
                proc->mmap = ptr->next;
            else
                ancestor->next = ptr->next;
            vm_unmappages(proc->pgtbl , ptr->begin , ptr->npages * PGSIZE , true);
            mmap_region_free(ptr);

            begin = begin + npages * PGSIZE;
            npages -= npages;
            if (ancestor == NULL)
                ptr = proc->mmap;
            else
                ptr = ancestor->next;
        } else if (ptr->begin == begin && ptr->npages > npages) { // 左对齐，整段包裹
            vm_unmappages(proc->pgtbl , ptr->begin , npages * PGSIZE , true);
            ptr->begin += npages * PGSIZE;
            ptr->npages -= npages;
            begin += npages * PGSIZE;
            npages -= npages;
            ancestor = ptr;
            ptr = ptr->next;
        } else if (ptr->begin == begin && ptr->npages < npages) { // 左对齐，未包裹
            if (ancestor == NULL)
                proc->mmap = ptr->next;
            else
                ancestor->next = ptr->next;
            vm_unmappages(proc->pgtbl , ptr->begin , ptr->npages * PGSIZE , true);
            begin = begin + ptr->npages * PGSIZE;
            npages -= ptr->npages;
            mmap_region_free(ptr);

            if (ancestor == NULL)
                ptr = proc->mmap;
            else
                ptr = ancestor->next;
        } else if (ptr->begin < begin && ptr->begin + ptr->npages * PGSIZE <= begin + npages * PGSIZE) {
            if (begin >= ptr->begin + ptr->npages * PGSIZE) { // 没有交集
                ancestor = ptr;
                ptr = ptr->next;
                continue;
            }

            vm_unmappages(proc->pgtbl , begin , ptr->begin + ptr->npages * PGSIZE - begin, true); // 只释放 ptr 的后半段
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
            vm_unmappages(proc->pgtbl , remove_start , remove_end - remove_start , true);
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
            if (pa == NULL) { // 用户物理内存耗尽: 撤销本次新增的页面, 堆保持原样
                uint64 undo_begin = start_va;
                if (cur_heap_top % PGSIZE != 0) // 堆顶所在页原本就已映射, 不属于本次新增
                    undo_begin += PGSIZE;
                if (undo_begin < pte)
                    vm_unmappages(pgtbl , undo_begin , pte - undo_begin , true);
                return -1;
            }
            vm_mappages(pgtbl , pte , (uint64)pa , PGSIZE , flag | PTE_U);
        }
    }

    return cur_heap_top + len;
}

// 用户堆空间减少, 返回新的堆顶地址
uint64 uvm_heap_ungrow(pgtbl_t pgtbl, uint64 cur_heap_top, uint32 len)
{
    if (cur_heap_top - len < 0x2000)
        return -1;

    uint64 unnecessary_va = (cur_heap_top - len) % PGSIZE == 0 ? cur_heap_top - len : ((cur_heap_top - len) / PGSIZE + 1) * PGSIZE;

    if (unnecessary_va >= cur_heap_top) // 页内收缩
        return cur_heap_top - len;

    vm_unmappages(pgtbl , unnecessary_va , cur_heap_top - unnecessary_va , true);
        
    return cur_heap_top - len;
}

// 处理函数栈增长导致的page fault事件
// 成功返回new_ustack_npage，失败返回-1
uint64 uvm_ustack_grow(pgtbl_t pgtbl, uint64 old_ustack_npage, uint64 fault_addr)
{
    if (fault_addr < MMAP_END || fault_addr >= TRAPFRAME - PGSIZE * old_ustack_npage)
        return -1;

    uint64 new_ustack_npage = old_ustack_npage;
    while (TRAPFRAME - PGSIZE * new_ustack_npage > fault_addr) {
        void *new_page = pmem_alloc(false);
        vm_mappages(pgtbl , TRAPFRAME - PGSIZE * new_ustack_npage - PGSIZE , (uint64)new_page , PGSIZE , PTE_R | PTE_W | PTE_U);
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
    vm_unmappages(pgtbl, TRAPFRAME, PGSIZE, false);   // 可以释放，因为trapframe是每个进程独有的
    vm_unmappages(pgtbl, TRAMPOLINE, PGSIZE, false); // 不能释放，因为所有进程共用区域
    destroy_pgtbl(pgtbl, 3);
}

// 连续虚拟空间的复制
// 在uvm_copy_pgtbl中使用
static int copy_range(pgtbl_t old, pgtbl_t new, uint64 begin, uint64 end)
{
    uint64 va, pa, page;
    int flags;
    pte_t *pte;

    for (va = begin; va < end; va += PGSIZE)
    {
        pte = vm_getpte(old, va, false);
        assert(pte != NULL, "uvm_copy_pgtbl: pte == NULL");
        assert((*pte) & PTE_V, "uvm_copy_pgtbl: pte not valid");

        pa = (uint64)PTE_TO_PA(*pte);
        flags = (int)PTE_FLAGS(*pte);

        page = (uint64)pmem_alloc_reserve(false, 0);
        if (page == 0)
            return -1; // 已经拷贝的页面留在new里, 由调用者销毁new时统一回收
        memmove((char *)page, (const char *)pa, PGSIZE);
        vm_mappages(new, va, page, PGSIZE, flags);
    }
    return 0;
}

// 拷贝页表 (拷贝并不包括 trapframe 和 trampoline)
// 拷贝的页表管理的物理页是原来页表的复制品
// 成功返回0, 用户物理内存不足返回-1 (此时new里只有部分页面, 调用者应销毁new)
int uvm_copy_pgtbl(pgtbl_t old, pgtbl_t new, uint64 heap_top, uint64 ustack_npage, mmap_region_t *mmap)
{
    if (copy_range(old , new , USER_BASE , heap_top % PGSIZE == 0 ? heap_top : (heap_top / PGSIZE + 1) * PGSIZE) < 0)
        return -1;
    if (copy_range(old , new , TRAPFRAME - ustack_npage * PGSIZE , TRAPFRAME) < 0)
        return -1;

    mmap_region_t *ptr = mmap;
    while (ptr != NULL){
        if (copy_range(old , new , ptr->begin , ptr->begin + ptr->npages * PGSIZE) < 0)
            return -1;
        ptr = ptr->next;
    }
    return 0;
}
