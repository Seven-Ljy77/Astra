#include "mod.h"

/*
	将ELF文件中的segment放入内存中制定位置
	inode逻辑区域: [seg_start, seg_start + len)
	进程地址空间: [va_start, va_start + len), 对应的物理页是存在的
*/
static bool load_segment(inode_t *ip, pgtbl_t pgtbl, 
	uint64 seg_start, uint64 va_start, uint32 len)
{
	assert(va_start % PGSIZE == 0, "load_segment: va aligned!");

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
			return false; /* 文件比program header声称的短 */
	}
	return true;
}

/* 将程序的代码区和数据区读入用户堆中, 返回new_heap_top */
static uint64 prepare_heap(pgtbl_t new_pgtbl, inode_t *ip, elf_header_t *eh)
{
	program_header_t ph;
	uint64 new_heap_top = USER_BASE, old_heap_top = USER_BASE;
	
	for (uint32 off = eh->ph_off; off < eh->ph_off + eh->ph_ent_num * sizeof(ph); off += sizeof(ph))
	{
		// 读入一个program header
		if (inode_read_data(ip, off, sizeof(ph), &ph, false) != sizeof(ph))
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
		// segment必须按地址递增且不超出用户堆范围
		if (ph.va < old_heap_top || ph.va + ph.mem_size > MMAP_BEGIN)
			return -1;

		// 页面权限取自program header: 数据段和bss需要可写
		int perm = 0;
		if (ph.flags & ELF_PROG_FLAG_READ)
			perm |= PTE_R;
		if (ph.flags & ELF_PROG_FLAG_WRITE)
			perm |= PTE_W;
		if (ph.flags & ELF_PROG_FLAG_EXEC)
			perm |= PTE_X;
		
		// 用户堆生长
		new_heap_top = uvm_heap_grow(new_pgtbl, old_heap_top,
						ph.va + ph.mem_size - old_heap_top, perm);
		if (new_heap_top != ph.va + ph.mem_size)
			return -1;
		old_heap_top = new_heap_top;

		// segment读入
		if (!load_segment(ip, new_pgtbl, ph.off, ph.va, ph.file_size))
			return -1;
	}

	return new_heap_top;
}

/* 准备栈空间用于存储输入参数(4KB), 设置arg_count, 返回sp */
static uint64 prepare_stack(pgtbl_t new_pgtbl, char **argv, int *arg_count)
{
	uint64 ustack_page;
	uint64 sp = TRAPFRAME, sp_base = TRAPFRAME - PGSIZE;
	uint64 sp_list[ELF_MAXARGS + 1];
	uint32 argc, arg_len;

	ustack_page = (uint64)pmem_alloc(false);
	vm_mappages(new_pgtbl, sp_base, ustack_page, PGSIZE, PTE_R | PTE_W | PTE_U);
	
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
	输入路径和参数
	成功返回argc, 失败返回-1
*/
int proc_exec(char *path, char **argv)
{
	proc_t *p = myproc();
	elf_header_t eh;
	pgtbl_t new_pgtbl = NULL;
	trapframe_t *new_tf = NULL;
	inode_t *ip = NULL;
	bool locked = false;

	/* step-0: 全新的trapframe和页表。失败时旧的地址空间保持原样 */
	new_tf = pmem_alloc(true);
	memmove(new_tf, p->tf, sizeof(*new_tf));
	new_pgtbl = proc_pgtbl_init((uint64)new_tf);

	/* step-1: 解析路径, ELF必须是普通数据文件 */
	ip = path_to_inode(path);
	if (ip == NULL)
		goto fail;
	inode_lock(ip);
	locked = true;
	if (ip->disk_info.type != INODE_TYPE_DATA)
		goto fail;

	/* step-2: 读取并检查ELF header */
	if (inode_read_data(ip, 0, sizeof(eh), &eh, false) != sizeof(eh))
		goto fail;
	if (eh.magic != ELF_MAGIC || eh.ph_ent_size != sizeof(program_header_t))
		goto fail;

	/* step-3: 载入各个segment */
	uint64 heap_top = prepare_heap(new_pgtbl, ip, &eh);
	if (heap_top == (uint64)-1)
		goto fail;

	/* step-4: 释放ELF的inode */
	inode_unlock(ip);
	inode_put(ip);
	ip = NULL;
	locked = false;

	/* step-5: 参数压入新的用户栈 */
	int argc = 0;
	uint64 sp = prepare_stack(new_pgtbl, argv, &argc);
	if (sp == (uint64)-1)
		goto fail;

	/* step-6: 释放旧的地址空间 (当前运行在内核页表上, 可以直接销毁) */
	uvm_destroy_pgtbl(p->pgtbl);
	pmem_free((uint64)p->tf, true);
	for (mmap_region_t *node = p->mmap; node != NULL; ) {
		mmap_region_t *next = node->next;
		mmap_region_free(node);
		node = next;
	}

	/* step-7: main(argc, argv) 的参数、入口地址和栈顶。argc经由系统调用返回值写入a0 */
	new_tf->a1 = sp;
	new_tf->sp = sp;
	new_tf->user_to_kern_epc = eh.entry;

	/* step-8: 更新进程字段。打开的文件和cwd保持不变 */
	p->pgtbl = new_pgtbl;
	p->tf = new_tf;
	p->heap_top = heap_top;
	p->ustack_npage = 1;
	p->mmap = NULL;

	char *name = path;
	for (char *c = path; *c != '\0'; c++)
		if (*c == '/')
			name = c + 1;
	int len = MIN(strlen(name), PROC_NAME_LEN - 1);
	memmove(p->name, name, len);
	p->name[len] = '\0';

	return argc;

fail:
	if (locked)
		inode_unlock(ip);
	if (ip != NULL)
		inode_put(ip);
	uvm_destroy_pgtbl(new_pgtbl);
	pmem_free((uint64)new_tf, true);
	return -1;
}
