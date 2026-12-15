/*
 * 来源: 本项目原创，拓展十二（线程）。GPL v2。
 * 参考: 把地址空间抽成带引用计数的对象，思路来自 Linux mm_struct；远程 TLB 刷新使用 RISC-V SBI RFENCE 扩展。
 */
/*
 * 用户地址空间对象 mm_t (Astra拓展十二: 多线程)
 *
 * 原来页表、堆顶、栈页数、mmap链表都直接放在proc_t里, 一个进程就是一个地址空间。
 * 有了线程以后, 同一进程的多个线程(proc_t)指向同一个mm_t, 用引用计数管理:
 *   - fork:   子进程新建一个mm_t, 写时复制父进程的页表
 *   - clone:  新线程和创建者共用mm_t, 引用数+1
 *   - exec:   新建mm_t, 换掉旧的, 旧的引用数-1
 *   - 退出:   引用数-1, 最后一个线程离开时销毁页表与mmap链表
 *
 * 每个线程有自己的trapframe页, 映射在共用页表中各自的槽位上 (TRAPFRAME_AT(slot), 见mem/type.h):
 * trampoline里的代码通过sscratch找到当前线程的trapframe, 所以只要虚拟地址不同就互不干扰。
 *
 * mm_t放在静态数组里: 地址空间的数量不会超过进程数N_PROC。
 */
#include "mod.h"
#include "../proc/type.h"

extern char trampoline[];

static mm_t mm_pool[N_PROC];
static spinlock_t mm_pool_lk; // 保护所有mm_t的ref (分配、增加、减少都在这把锁下)

void mm_init(void)
{
    spinlock_init(&mm_pool_lk, "mm_pool");
    for (int i = 0; i < N_PROC; i++) {
        spinlock_init(&mm_pool[i].lk, "mm");
        mm_pool[i].ref = 0;
    }
}

/*
    新建一个空的地址空间: 页表里只有trampoline, 还没有任何trapframe槽位
    内核页耗尽或者mm_t用完时返回NULL
*/
mm_t *mm_alloc(void)
{
    mm_t *mm = NULL;
    spinlock_acquire(&mm_pool_lk);
    for (int i = 0; i < N_PROC; i++)
        if (mm_pool[i].ref == 0) {
            mm = &mm_pool[i];
            mm->ref = 1;
            break;
        }
    spinlock_release(&mm_pool_lk);
    if (mm == NULL)
        return NULL;

    mm->pgtbl = pmem_alloc_reserve(true, 0);
    if (mm->pgtbl == NULL ||
        vm_mappages(mm->pgtbl, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X) < 0) {
        if (mm->pgtbl != NULL)
            uvm_destroy_pgtbl(mm->pgtbl);
        mm->pgtbl = NULL;
        spinlock_acquire(&mm_pool_lk);
        mm->ref = 0;
        spinlock_release(&mm_pool_lk);
        return NULL;
    }
    mm->heap_top = mm->heap_base = 0;
    mm->ustack_npage = 0;
    mm->mmap = NULL;
    mm->tf_slots = 0;
    return mm;
}

/* 又一个线程开始使用mm */
void mm_get(mm_t *mm)
{
    spinlock_acquire(&mm_pool_lk);
    assert(mm->ref > 0, "mm_get: free mm");
    mm->ref++;
    spinlock_release(&mm_pool_lk);
}

/*
    一个线程不再使用mm (调用前它的trapframe槽位已经用mm_unmap_tf撤销)
    最后一个使用者离开时: 释放mmap链表、用户页面和页表
*/
void mm_put(mm_t *mm)
{
    spinlock_acquire(&mm_pool_lk);
    assert(mm->ref > 0, "mm_put: free mm");
    int left = --mm->ref;
    if (left == 0)
        mm->ref = -1; /* 正在销毁: 还不能被mm_alloc拿走 */
    spinlock_release(&mm_pool_lk);
    if (left > 0)
        return;

    for (mmap_region_t *r = mm->mmap; r != NULL;) {
        mmap_region_t *next = r->next;
        mmap_region_free(r);
        r = next;
    }
    mm->mmap = NULL;
    uvm_destroy_pgtbl(mm->pgtbl);
    mm->pgtbl = NULL;
    mm->heap_top = mm->heap_base = 0;
    mm->ustack_npage = 0;
    mm->tf_slots = 0;
    spinlock_acquire(&mm_pool_lk);
    mm->ref = 0;
    spinlock_release(&mm_pool_lk);
}

/*
    给一个线程的trapframe页分配槽位并映射 (只有内核可以访问, 不带PTE_U)
    返回映射的虚拟地址; 槽位用完或者内核页耗尽返回0
*/
uint64 mm_map_tf(mm_t *mm, void *tf)
{
    spinlock_acquire(&mm->lk);
    int slot = -1;
    for (int i = 0; i < MAX_THREADS; i++)
        if (!(mm->tf_slots & (1u << i))) {
            slot = i;
            break;
        }
    uint64 va = 0;
    if (slot >= 0 && vm_mappages(mm->pgtbl, TRAPFRAME_AT(slot), (uint64)tf, PGSIZE, PTE_R | PTE_W) == 0) {
        mm->tf_slots |= 1u << slot;
        va = TRAPFRAME_AT(slot);
    }
    spinlock_release(&mm->lk);
    return va;
}

/* 撤销线程的trapframe映射, 槽位可以再给新线程用 (trapframe页本身由调用者释放) */
void mm_unmap_tf(mm_t *mm, uint64 va)
{
    int slot = (int)((TRAPFRAME - va) / PGSIZE);
    assert(va <= TRAPFRAME && slot < MAX_THREADS && (TRAPFRAME - va) % PGSIZE == 0, "mm_unmap_tf: bad va");
    spinlock_acquire(&mm->lk);
    vm_unmappages(mm->pgtbl, va, PGSIZE, false);
    mm->tf_slots &= ~(1u << slot);
    spinlock_release(&mm->lk);
}

/*
    TLB一致性 (TLB shootdown)
    撤销映射、去掉写权限、换掉物理页之后, 本核和其他核的TLB里可能还有旧的项。本核用sfence.vma刷新;
    地址空间只有一个线程在用时, 其他核上不会有它的项 (返回用户态时trampoline写satp后会刷新整个TLB),
    否则请OpenSBI让其他核执行sfence.vma (SBI RFENCE扩展; OpenSBI等其他核完成后才返回)
    这里不区分地址, 也没有记录线程在哪些核上运行过, 直接刷新其他所有核的全部TLB: 核数少, 简单可靠
*/
void mm_tlb_shootdown(mm_t *mm)
{
    sfence_vma();
    if (mm == NULL || mm->ref <= 1) /* 不加锁读ref: 新线程在mm_get之后才会运行, 读到旧值时它还没有缓存任何项 */
        return;
#ifndef NO_SHOOTDOWN
    uint64 mask = ((1ul << NCPU) - 1) & ~(1ul << mycpuid());
    if (mask != 0)
        sbi_remote_sfence_vma(mask, 0, 0, 0);
#endif
}

/*
    指令缓存一致性 (fence.i)
    RISC-V不保证取指令能看到此前用普通写指令写入的内容: 物理页原来放过别的程序的代码, exec把它重新分配、
    写入新代码之后, 某个核的指令缓存里可能还是旧的。fence.i只对执行它的核有效, 而新程序可能在任何一个核上运行。
    做法: 每次写入代码把全局的代数加1, 每个核返回用户态之前发现自己落后了就执行一次fence.i。
    代数没有变化时只多一次比较; 不必在exec时打断其他核。
    (QEMU会自己发现代码被修改, 缺少fence.i不会出错; 真实硬件上才有影响)
*/
static volatile uint64 code_gen = 0;
static uint64 cpu_code_gen[NCPU]; // 每个核上一次fence.i时的代数

void icache_code_written(mm_t *mm)
{
    __sync_fetch_and_add(&code_gen, 1); // 带屏障: 看到新代数的核一定能看到此前写入的代码
    /* 同一进程的其他线程可能正在用户态运行, 不经过返回用户态的检查: 直接让其他核执行 */
    if (mm != NULL && mm->ref > 1) {
        uint64 mask = ((1ul << NCPU) - 1) & ~(1ul << mycpuid());
        sbi_remote_fence_i(mask, 0);
    }
}

void icache_sync(void)
{
    uint64 gen = code_gen;
    int cpu = mycpuid();
    if (cpu_code_gen[cpu] != gen) {
        __sync_synchronize();
        fence_i();
        cpu_code_gen[cpu] = gen;
    }
}

/* 使用mm的线程数 */
int mm_users(mm_t *mm)
{
    spinlock_acquire(&mm_pool_lk);
    int n = mm->ref;
    spinlock_release(&mm_pool_lk);
    return n;
}
