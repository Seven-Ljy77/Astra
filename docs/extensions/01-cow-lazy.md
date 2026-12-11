> [文档索引](../README.md) · [下一章 →](02-pipe-shell.md)

# 1 写时复制 fork 与懒分配

## 1.1 基础版本的逻辑

| 操作 | 基础版本的做法 | 代码位置（`base-lab9`） |
| --- | --- | --- |
| `fork` | `uvm_copy_pgtbl` 依次对“代码+数据+堆”、用户栈、每个 mmap 区域调用 `copy_range`；`copy_range` 对每一页 `pmem_alloc` 一个新物理页，`memmove` 复制 4KB，再映射到子进程页表 | `mem/uvm.c` `copy_range` |
| `brk` 增长 | `uvm_heap_grow` 对新增范围的每一页立刻 `pmem_alloc` 并映射 | `mem/uvm.c` `uvm_heap_grow` |
| `mmap` | `uvm_mmap` 登记区域后立刻为每一页分配物理页并映射 | `mem/uvm.c` `uvm_mmap` |
| 缺页异常（scause 13/15） | 只处理一种情况：访问地址在用户栈下方时 `uvm_ustack_grow` 扩栈；其他情况直接杀死进程 | `trap/trap_user.c` |
| 内核访问用户内存（`copyin/copyout`） | `user_va_to_pa` 要求 PTE 已经存在并带有对应权限，否则视为非法地址 | `mem/uvm.c` |
| 释放物理页 | 空闲链表按地址有序；释放时从头遍历找插入位置，顺便检查重复释放，O(空闲页数) | `mem/pmem.c` `pmem_free` |

存在的问题：
- 一个占用 8MB 的进程 `fork` 要复制 2048 页，而 shell 场景里子进程往往马上 `exec`，复制的内容立即被丢弃。
- 申请了很大的堆或 mmap 却只用一小部分时，没用到的部分也占着物理页。
- 用户页的释放需要遍历空闲链表，页数多时很慢。

## 1.2 现在的逻辑（概述）

1. **用户物理页有引用计数**：同一个物理页可以被多个页表映射，引用数减到 0 才真正回收。
2. **fork 只复制页表**：父子进程共享所有数据页。原本可写的页在父子两边都被改成只读并打上 `PTE_COW` 标记。
3. **谁先写谁复制**：任何一方写 COW 页触发缺页异常，内核为它复制一份私有页（如果它已经是唯一使用者，就直接恢复可写，不必复制）。
4. **懒分配**：`brk`、`mmap` 只记录边界，不分配物理页；第一次访问时缺页处理分配一个清零的页。用户栈本来就按需增长，现在也走同一个入口。
5. **统一缺页处理 `uvm_fault`**：用户态缺页、内核代表用户访问内存（系统调用读写用户缓冲区）都调用它。

## 1.3 关键数据结构

| 名称 | 位置 | 说明 |
| --- | --- | --- |
| `PTE_COW` | `mem/type.h`，PTE 第 8 位 | RISC-V PTE 的第 8、9 位（RSW）留给软件使用，这里用第 8 位表示“这是写时复制页”。COW 页的 `PTE_W` 一定是 0。 |
| `page_ref[MAX_USER_PAGES]` | `mem/pmem.c` | 每个用户物理页一个 `uint16` 引用数，下标是页在用户区域内的序号 `(pa - user_region.begin) / PGSIZE`，由用户区域的锁 `user_region.lk` 保护。0 表示空闲。 |
| `stat_cow_faults` / `stat_lazy_faults` | `mem/uvm.c` | 累计的写时复制缺页次数、懒分配缺页次数，由 `sys_memstat` 返回给用户。 |

引用计数的接口：

| 函数 | 作用 |
| --- | --- |
| `pmem_alloc(false)` / `pmem_alloc_reserve(false, n)` | 分配用户页，引用数置 1 |
| `pmem_ref_inc(pa)` | 引用数 +1（fork 共享页面时调用） |
| `pmem_ref_get(pa)` | 读引用数（判断 COW 页是否已经只剩自己在用） |
| `pmem_free(pa, false)` | 引用数 -1；减到 0 才放回空闲链表。用户页改为 O(1) 头插，重复释放由“引用数已经是 0”检测 |

内核页（页表、trapframe、管道等）不共享，仍然使用原来按地址有序的空闲链表。

## 1.4 关键流程

### (a) fork：`uvm_copy_pgtbl` → `copy_range`

对父进程每一个已经映射的用户页（未分配的懒分配页直接跳过）：

1. 取出物理地址 `pa`。
2. 如果父进程的 PTE 可写：清掉 `PTE_W`、置上 `PTE_COW`。
3. 用同样的权限（含 `PTE_COW`）把 `pa` 映射到子进程页表。
4. `pmem_ref_inc(pa)`。

全部完成后 `sfence.vma` 刷新本核 TLB（父进程的 PTE 被去掉了写权限，TLB 里可能还缓存着可写的旧项）。
代码段本来就是只读的，直接共享，不需要 COW 标记。fork 不再需要为数据页分配内存，因此也不会因为数据页而内存不足。

示例：父进程有一个可写的堆页 P，fork 之后：

| 时刻 | 父进程 PTE | 子进程 PTE | P 的引用数 |
| --- | --- | --- | --- |
| fork 前 | P，可写 | — | 1 |
| fork 后 | P，只读 + COW | P，只读 + COW | 2 |
| 子进程写入后 | P，只读 + COW | P'（新复制），可写 | 1 |
| 父进程再写入 | P，可写（引用数为 1，直接恢复，不复制） | P'，可写 | 1 |

### (b) 缺页处理：`uvm_fault(p, va, write)`

| 情况 | 处理 | 计数 |
| --- | --- | --- |
| `va` 不在用户空间（`< USER_BASE` 或 `>= TRAPFRAME`） | 返回 -1（非法访问） | — |
| PTE 存在、是 COW 页、访问是写 | `cow_break`：引用数为 1 则直接恢复 `PTE_W`；否则分配新页、复制 4KB、替换 PTE、`pmem_free` 旧页（引用数 -1） | COW |
| PTE 存在，其他情况（例如写只读的代码段） | 返回 -1（非法访问） | — |
| PTE 不存在，地址在用户栈下方（`MMAP_END` 到栈底之间） | `uvm_ustack_grow` 扩栈，可能一次扩多页 | 懒分配 |
| PTE 不存在，地址在堆内（`< heap_top`）或某个 mmap 区域内 | 分配一个清零页并映射为可读写 | 懒分配 |
| 其他 | 返回 -1（非法访问） | — |

分配失败（物理内存耗尽）也返回 -1。调用者据此决定后果：用户态缺页则杀死该进程，系统调用则返回错误。

> 后续修正：上面"内核本身不会 panic"只对用户页成立。映射页面时如果需要新的页表页而内核页已经用完，`vm_mappages` 仍然会 panic；fork、exec 等路径也一样。[第 10 章](10-oom.md)修复了这个问题，现在内存不足时缺页返回 `UVM_NOMEM`，进程以"out of memory"被终止。

### (c) 调用 `uvm_fault` 的两个入口

| 入口 | 位置 | 说明 |
| --- | --- | --- |
| 用户态缺页 | `trap/trap_user.c`，scause 13（读）/ 15（写） | 成功则返回用户态重新执行出错的那条指令；失败按非法访问处理，打印信息后 `proc_exit(-1)` |
| 内核代表用户访问 | `mem/uvm.c` `user_va_to_pa` | `uvm_copyin/uvm_copyout/uvm_copyin_str` 发现页不存在或权限不够（写 COW 页）时，先调用 `uvm_fault`，成功后重新查 PTE |

第二个入口很重要。例如 `read(fd, buf, n)` 中的 `buf` 可能是刚 `brk` 出来、从没访问过的堆，或者是 fork 后与父进程共享的 COW 页。内核往里写之前必须先分配或复制，否则要么失败，要么写到父子共享的页上，破坏父进程的数据。

### (d) 懒分配的边界检查

`brk` 和 `mmap` 不再逐页分配，但如果申请的页数已经超过当前全部空闲用户页，一定无法满足，因此直接返回 -1，与基础版本“内存不足时返回错误”的语义保持一致。
`brk` 收缩、`munmap`、进程退出时，未分配的页 PTE 本来就无效，`vm_unmappages` 会跳过；已分配的页通过 `pmem_free` 减引用数。

## 1.5 新旧对比

| 场景 | 基础版本 | 现在 |
| --- | --- | --- |
| fork 一个有 N 个已访问页的进程 | 分配并复制 N 页 | 只复制页表；数据页引用数 +1 |
| fork 后子进程立即 exec | N 页复制后又被释放 | 没有数据页复制 |
| 父子进程写同一页 | 各自已经有私有副本 | 第一次写时复制，之后各自独立 |
| `brk(+100 页)` 后只用 1 页 | 占用 100 页 | 占用 1 页 |
| 释放一个用户页 | O(空闲页数) 有序插入 | O(1) |
| 系统调用写入未访问的堆缓冲区 | 页早已分配，直接写 | 先缺页分配，再写 |

## 1.6 代码位置

| 函数 / 符号 | 文件 | 作用 |
| --- | --- | --- |
| `page_ref`、`pmem_ref_inc`、`pmem_ref_get`、`pmem_free` | `src/kernel/mem/pmem.c` | 用户页引用计数 |
| `copy_range`、`uvm_copy_pgtbl` | `src/kernel/mem/uvm.c` | fork 时共享页面并设置 COW |
| `uvm_fault`、`cow_break`、`in_mmap_region` | `src/kernel/mem/uvm.c` | 统一缺页处理 |
| `user_va_to_pa` | `src/kernel/mem/uvm.c` | 内核代表用户访问内存时调用缺页处理 |
| `uvm_mmap`、`sys_brk` | `src/kernel/mem/uvm.c`、`src/kernel/syscall/sysfunc.c` | 懒分配（只登记边界） |
| `trap_user_handler` 中 case 13/15 | `src/kernel/trap/trap_user.c` | 用户态缺页入口 |
| `sys_memstat` | `src/kernel/syscall/sysfunc.c` | 返回空闲页数与缺页统计 |
| `#ifdef EAGER_FORK` | `src/kernel/mem/uvm.c` | 对照实验：回到立即复制 |

## 1.7 测试：`test_6`

运行：`make run PROG=test_6`。检查项（实际输出全部为 `[ ok ]`，最后是 `all checks passed`）：

| 检查项 | 验证的机制 |
| --- | --- |
| `brk` 增加 100 页不占用物理页、不产生缺页 | 堆懒分配 |
| 逐页访问 100 页，恰好分配 100 页、产生 100 次懒分配缺页 | 按需分配 |
| 懒分配页中未写过的字节为 0 | 新页清零 |
| `mmap` 64 页不占用物理页；访问 1 页只分配 1 页 | mmap 懒分配 |
| `read(/dev/zero)` 直接写入未访问的 mmap 页，读回为 0 | 内核代访问触发缺页 |
| fork 后子进程读取全部数据，不复制任何页 | 读共享 |
| 子进程写 10 页，恰好复制 10 页、产生 10 次 COW 缺页 | 写时复制 |
| 子进程退出后它的私有副本全部归还 | 引用计数回收 |
| 父进程的数据不受子进程写入影响 | 隔离性 |
| 父进程先写，子进程仍看到 fork 时刻的值 | 父进程一方的 COW |
| 子进程通过 `read` 系统调用写 COW 页，父进程数据不变 | 内核代访问 COW 页 |

性能对照：一个已访问 2048 页（8MB）的进程执行一次 `fork`（两次运行）：

| 方式 | fork 耗时 | fork 消耗的用户页 |
| --- | --- | --- |
| 写时复制（默认） | 968 us / 901 us | 1 |
| 立即复制（`EAGER_FORK=1`） | 5052 us / 4236 us | 2056 |

## 1.8 限制

- `exec` 加载 ELF 仍然一次性读入全部段（没有做按需从文件载入）。
- 没有换页（swap），物理内存耗尽时缺页处理失败，进程被终止。
- 进程同一时刻只在一个核上运行，切换到用户态时会执行 `sfence.vma`，因此修改 PTE 后只需要刷新本核 TLB，不需要跨核 TLB 击落。

---

> [文档索引](../README.md) · [下一章 →](02-pipe-shell.md)
