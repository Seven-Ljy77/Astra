/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/*
 * exec: 用ELF文件的内容替换当前进程的用户地址空间
 * 来源: ECNU-OSLAB-2026 lab9框架 (load_segment/prepare_heap/prepare_stack由教师给出, 本项目做了权限和合法性检查的补充, proc_exec由本项目实现)
 */
#include "mod.h"
#include "../rust/mod.h"

/*
	将ELF文件中的segment放入内存中制定位置
	inode逻辑区域: [seg_start, seg_start + len)
	进程地址空间: [va_start, va_start + len), 对应的物理页是存在的
	成功返回0; 段内容超出文件范围或读不够时返回-1 (Astra修复: 原来直接panic,
	一个被截断的可执行文件就能让内核停机; 现在只让这次exec失败)
*/
static int load_segment(inode_t *ip, pgtbl_t pgtbl,
	uint64 seg_start, uint64 va_start, uint32 len)
{
	assert(va_start % PGSIZE == 0, "load_segment: va aligned!");

	/* 段内容必须完整地在文件里: 在64位上比较, 保证下面转换成uint32的文件偏移不会截断 */
	if (seg_start > ip->disk_info.size || len > ip->disk_info.size - seg_start)
		return -1;

	pte_t *pte;
	uint64 pa;
	uint32 read_len, cut_len;

	for (read_len = 0; read_len < len; read_len += PGSIZE)
	{
		/* 获取物理内存地址 */
		pte = vm_getpte(pgtbl, va_start + read_len, false);
		pa = PTE_TO_PA(*pte);
		assert(pa != 0, "load_segment: invalid pa!");

		/* 读入segment的一部分 */
		cut_len = MIN(len - read_len, PGSIZE);
		if (inode_read_data(ip, (uint32)seg_start + read_len, cut_len, (void*)pa, false) != cut_len)
			return -1; /* 例如读到了文件里的空洞 */
	}
	return 0;
}

/* 按照segment自己声明的权限映射页面 (可写的一定可读) */
static int seg_perm(uint32 flags)
{
	int perm = 0;
	if (flags & ELF_PROG_FLAG_READ)  perm |= PTE_R;
	if (flags & ELF_PROG_FLAG_WRITE) perm |= PTE_R | PTE_W;
	if (flags & ELF_PROG_FLAG_EXEC)  perm |= PTE_R | PTE_X;
	if (perm == 0)
		perm = PTE_R;
	return perm;
}

#ifdef ASTRA_RUST

/*
	ELF的解析与校验交给Rust (src/kernel/rust/src/elf.rs), C只做文件读取和页表操作 (Astra拓展)
	段允许占据的地址范围: 不低于USER_BASE, 不进入mmap区域;
	另外uvm_heap_grow的长度参数是uint32, 所以段的末尾离USER_BASE不能超过4GB
*/
#define ELF_VA_MIN ((uint64)USER_BASE)
#define ELF_VA_MAX MIN((uint64)MMAP_BEGIN, (uint64)USER_BASE + 0xFFFFF000ul)

/* 读入文件开头(至多一页)交给Rust校验, 成功返回0并填写img, 失败打印原因并返回-1 */
static int parse_elf(inode_t *ip, char *path, elf_image_t *img)
{
	uint8 *page = pmem_alloc_reserve(true, 0); /* 4KB的缓冲区放不进内核栈 */
	if (page == NULL)
		return -1;
	uint32 file_size = ip->disk_info.size;
	uint32 n = inode_read_data(ip, 0, MIN(file_size, (uint32)PGSIZE), page, false);
	int ret = rs_elf_parse(page, n, file_size, ELF_VA_MIN, ELF_VA_MAX, img);
	pmem_free((uint64)page, true);
	if (ret < 0) {
		printf("exec %s: rejected: %s\n", path, rs_elf_strerror(ret));
		return -1;
	}
	return 0;
}

/*
	按Rust给出的段表载入程序, 返回new_heap_top
	段表已经过校验: 地址页对齐、递增且不重叠, 段内容完整地位于文件内;
	load_segment的返回值仍然检查, 作为纵深防御 (即使校验有遗漏, 也只是exec失败)
*/
static uint64 prepare_heap_rs(pgtbl_t new_pgtbl, inode_t *ip, elf_image_t *img)
{
	uint64 heap_top = USER_BASE;
	for (uint32 i = 0; i < img->nseg; i++) {
		elf_seg_t *seg = &img->seg[i];
		uint64 seg_end = seg->va + seg->mem_size;
		/* seg_end - heap_top < 4GB由ELF_VA_MAX保证, 转换成uint32不会截断 */
		uint64 top = uvm_heap_grow(new_pgtbl, heap_top, (uint32)(seg_end - heap_top), seg_perm(seg->flags));
		if (top != seg_end)
			return -1;
		heap_top = top;
		if (load_segment(ip, new_pgtbl, seg->off, seg->va, seg->file_size) < 0)
			return -1;
	}
	return heap_top;
}

#else /* !ASTRA_RUST: C实现, RUST=0时使用, 也作为对照 */

/*
	将程序的代码区和数据区读入用户堆中, 返回new_heap_top
	Astra修复 (只修安全问题, 格式层面的完整校验由Rust版负责):
	  - 程序头表必须完整地在文件内, 偏移用64位计算, 不再截断成uint32
	  - 段内容必须在文件内 (load_segment检查), 读不够时exec失败而不是内核panic
*/
static uint64 prepare_heap(pgtbl_t new_pgtbl, inode_t *ip, elf_header_t *eh)
{
	program_header_t ph;
	uint64 new_heap_top = USER_BASE, old_heap_top = USER_BASE;
	uint64 ph_end = eh->ph_off + (uint64)eh->ph_ent_num * sizeof(ph);

	if (ph_end < eh->ph_off || ph_end > ip->disk_info.size)
		return -1;

	for (uint64 off = eh->ph_off; off < ph_end; off += sizeof(ph))
	{
		// 读入一个program header
		if (inode_read_data(ip, (uint32)off, sizeof(ph), &ph, false) != sizeof(ph)) /* off < ph_end <= 文件大小, 不会截断 */
			return -1;
		
		// 判断是否有必要载入
		if (ph.type != ELF_PROG_LOAD)
			continue;
		
		// program header参数的合法性检查
		if (ph.mem_size < ph.file_size)
			return -1;
		if (ph.va + ph.mem_size < ph.va)
			return -1;
		if (ph.va % PGSIZE != 0)
			return -1;
		if (ph.va < old_heap_top || ph.off + ph.file_size < ph.off)
			return -1;
		if (ph.mem_size == 0)
			continue;

		int perm = seg_perm(ph.flags);

		// 用户堆生长
		new_heap_top = uvm_heap_grow(new_pgtbl, old_heap_top,
						ph.va + ph.mem_size - old_heap_top, perm);
		if (new_heap_top != ph.va + ph.mem_size)
			return -1;
		old_heap_top = new_heap_top;

		// segment读入
		if (ph.file_size > 0xFFFFFFFFul || load_segment(ip, new_pgtbl, ph.off, ph.va, (uint32)ph.file_size) < 0)
			return -1;
	}

	return new_heap_top;
}

#endif /* ASTRA_RUST */

/* 准备栈空间用于存储输入参数(4KB), 设置arg_count, 返回sp */
static uint64 prepare_stack(pgtbl_t new_pgtbl, char **argv, int *arg_count)
{
	uint64 ustack_page;
	uint64 sp = USTACK_TOP, sp_base = USTACK_TOP - PGSIZE;
	uint64 sp_list[ELF_MAXARGS + 1];
	uint32 argc, arg_len;

	ustack_page = (uint64)pmem_alloc_reserve(false, 0);
	if (ustack_page == 0)
		return -1;
	if (vm_mappages(new_pgtbl, sp_base, ustack_page, PGSIZE, PTE_R | PTE_W | PTE_U) < 0) {
		pmem_free(ustack_page, false);
		return -1;
	}
	
	for (argc = 0; argv[argc] != NULL; argc++)
	{
		if (argc >= ELF_MAXARGS)
			return -1;
		
		arg_len = strlen(argv[argc]) + 1;
		sp -= ALIGN_UP(arg_len, 16);
		if (sp < sp_base)
			return -1;
		
		uvm_copyout(new_pgtbl, sp, (uint64)argv[argc], arg_len);

		sp_list[argc] = sp;
	}
	sp_list[argc] = 0;

	arg_len = (argc + 1) * sizeof(uint64);
	sp -= ALIGN_UP(arg_len, 16);
	if (sp < sp_base)
		return -1;

	uvm_copyout(new_pgtbl, sp, (uint64)sp_list, arg_len);

	*arg_count = argc;

	return sp;
}

/*
	执行ELF文件
	输入路径和参数 (argv是内核地址空间中以NULL结尾的字符串数组)
	成功返回argc, 失败返回-1 (此时进程的原有内容不受影响)

	整体思路: 先在全新的页表上把新程序完整地搭建出来, 全部成功以后才释放旧资源并切换过去,
	这样中途任何一步失败都不会破坏调用者原有的地址空间。
*/
int proc_exec(char *path, char **argv)
{
	proc_t *p = myproc();
#ifdef ASTRA_RUST
	elf_image_t img;
#else
	elf_header_t eh;
#endif
	int argc = 0;

	/* 其他线程应当已经被thread_exec_prepare结束 (见syscall.c) */
	if (p->leader->nlive > 1)
		return -1;
	uint64 new_heap_top, sp, entry;

	/* step-1: 解析路径, 获取ELF文件的inode */
	inode_t *ip = path_to_inode(path);
	if (ip == NULL)
		return -1;
	inode_lock(ip);

	/* step-2: 读取并检查ELF header */
#ifdef ASTRA_RUST
	if (ip->disk_info.type != INODE_TYPE_DATA || parse_elf(ip, path, &img) < 0) {
		inode_unlock(ip);
		inode_put(ip);
		return -1;
	}
	entry = img.entry;
#else
	if (ip->disk_info.type != INODE_TYPE_DATA ||
		inode_read_data(ip, 0, sizeof(eh), &eh, false) != sizeof(eh) ||
		eh.magic != ELF_MAGIC || eh.ph_ent_size != sizeof(program_header_t)) {
		inode_unlock(ip);
		inode_put(ip);
		return -1;
	}
	entry = eh.entry;
#endif

	/*
		step-0: 全新的地址空间 (Astra拓展十二: mm_t); trapframe这一页仍然使用进程现有的,
		映射在新地址空间的槽位0 (新程序只有一个线程)
	*/
	mm_t *new_mm = mm_alloc();
	uint64 new_tf_va = new_mm != NULL ? mm_map_tf(new_mm, p->tf) : 0;
	if (new_tf_va == 0) { /* 内核页耗尽 */
		if (new_mm != NULL)
			mm_put(new_mm);
		inode_unlock(ip);
		inode_put(ip);
		return -1;
	}
	pgtbl_t new_pgtbl = new_mm->pgtbl;

	/* step-3: 将各个segment载入用户堆区域, step-4: 随后释放ELF的inode */
#ifdef ASTRA_RUST
	new_heap_top = prepare_heap_rs(new_pgtbl, ip, &img);
#else
	new_heap_top = prepare_heap(new_pgtbl, ip, &eh);
#endif
	inode_unlock(ip);
	inode_put(ip);
	if (new_heap_top == (uint64)-1) {
		mm_unmap_tf(new_mm, new_tf_va);
		mm_put(new_mm);
		return -1;
	}

	icache_code_written(NULL); /* 新代码已经写入内存; 新的地址空间还没有线程在运行 */

	/* step-5: 将参数列表放入用户栈 */
	sp = prepare_stack(new_pgtbl, argv, &argc);
	if (sp == (uint64)-1) {
		mm_unmap_tf(new_mm, new_tf_va);
		mm_put(new_mm);
		return -1;
	}

	/* step-6: 新的地址空间构建完毕, 换上它, 放弃旧的 (最后一个使用者销毁页表与mmap链表) */
	new_mm->heap_top = new_heap_top;
	new_mm->heap_base = new_heap_top;
	new_mm->ustack_npage = 1;
	mm_t *old_mm = p->mm;
	uint64 old_tf_va = p->tf_va;
	p->mm = new_mm;
	p->tf_va = new_tf_va;
	mm_unmap_tf(old_mm, old_tf_va);
	mm_put(old_mm);

	/* step-7: 设置返回用户态的环境: 入口地址 / 栈指针 / main(argc, argv)的第二个参数 */
	/* (第一个参数argc由系统调用的返回值放入a0) */
	p->tf->user_to_kern_epc = entry;
	p->tf->sp = sp;
	p->tf->a1 = sp;
	fpu_reset(p); /* 新程序看不到原来程序留在浮点寄存器里的值 */

	/* step-8: 更新进程的相关字段 (进程名取路径的最后一级) */
	char *name = path;
	for (char *c = path; *c != '\0'; c++) {
		if (*c == '/' && *(c + 1) != '\0')
			name = c + 1;
	}
	int i;
	for (i = 0; i < PROC_NAME_LEN - 1 && name[i] != '\0' && name[i] != '/'; i++)
		p->name[i] = name[i];
	p->name[i] = '\0';

	signal_exec(p); /* 原来的信号处理函数不在新程序里了, 恢复为默认动作 */

	return argc;
}
