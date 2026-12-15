/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab2 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once

typedef struct proc proc_t;

/* pmem.c: 物理内存管理逻辑 */

void pmem_init(void);
void *pmem_alloc(bool in_kernel);
void *pmem_alloc_reserve(bool in_kernel, uint32 reserve);
void pmem_set_reclaim(uint32 (*fn)(uint32 npages, bool in_kernel));
void *pmem_cache_alloc(uint32 reserve);
void pmem_cache_free(uint64 pa);
bool pmem_is_kernel_page(uint64 pa);
uint32 pmem_cached(void);
void pmem_free(uint64 page, bool in_kernel);
void pmem_ref_inc(uint64 pa);
uint32 pmem_ref_get(uint64 pa);
void pmem_total(uint32 *kernel_pages, uint32 *user_pages);
void pmem_stat(uint32 *free_pages_in_kernel, uint32 *free_pages_in_user);

/* kvm.c: 内核态虚拟内存管理 + 页表通用函数 */

pte_t *vm_getpte(pgtbl_t pgtbl, uint64 va, bool alloc);
int vm_mappages(pgtbl_t pgtbl, uint64 va, uint64 pa, uint64 len, int perm) __attribute__((warn_unused_result));
void vm_unmappages(pgtbl_t pgtbl, uint64 va, uint64 len, bool freeit);
void vm_print(pgtbl_t pgtbl);
void kvm_init();
void kvm_inithart();

/* uvm.c: 用户态虚拟内存管理 */

int uvm_copyin(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 len);
int uvm_copyout(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 len);
int uvm_copyin_str(pgtbl_t pgtbl, uint64 dst, uint64 src, uint32 maxlen);
void uvm_show_mmaplist(mmap_region_t *mmap);
uint64 uvm_mmap(uint64 begin, uint32 npages, int perm);
uint64 uvm_munmap(uint64 begin, uint32 npages);
uint64 uvm_heap_grow(pgtbl_t pgtbl, uint64 cur_heap_top, uint32 len, int flag);
uint64 uvm_heap_ungrow(mm_t *mm, uint64 cur_heap_top, uint32 len);
uint64 uvm_ustack_grow(pgtbl_t pgtbl, uint64 old_ustack_npage, uint64 fault_addr);
int uvm_fault(proc_t *p, uint64 va, bool write);
void uvm_fault_stat(uint64 *cow_faults, uint64 *lazy_faults);
void uvm_destroy_pgtbl(pgtbl_t pgtbl);

// mm.c: 用户地址空间对象 (Astra拓展十二)
void mm_init(void);
mm_t *mm_alloc(void);                  // 新建空的地址空间 (只有trampoline), 失败返回NULL
void mm_get(mm_t *mm);                 // 引用数+1
void mm_put(mm_t *mm);                 // 引用数-1, 为0时销毁
uint64 mm_map_tf(mm_t *mm, void *tf);  // 给trapframe分配槽位并映射, 返回虚拟地址, 失败返回0
void mm_unmap_tf(mm_t *mm, uint64 va); // 撤销trapframe槽位
int mm_users(mm_t *mm);                // 使用它的线程数
void icache_code_written(mm_t *mm);    // 往可执行页面写入了代码 (exec、复制可执行页)
void icache_sync(void);                // 返回用户态之前: 本核还没有看到最近写入的代码就执行fence.i
void mm_tlb_shootdown(mm_t *mm);       // 页表项被收紧或撤销后: 刷新本核的TLB, 共用的地址空间还要刷新其他核
int uvm_copy_pgtbl(pgtbl_t old, pgtbl_t new, uint64 heap_top, uint64 ustack_npage, mmap_region_t *mmap);

/* mmap.c: mmap_node仓库管理 */

void mmap_init();
mmap_region_t *mmap_region_alloc();
void mmap_region_free(mmap_region_t *mmap);
void mmap_show_nodelist();
