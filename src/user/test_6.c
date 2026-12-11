/*
 * 来源: 本项目原创，拓展一的测试。GPL v2。
 */
/*
	测试六 (Astra拓展) 写时复制fork + 懒分配
	1. 懒分配: brk/mmap只移动边界, 第一次访问才占用物理页
	2. 写时复制: fork不复制数据页; 谁先写谁复制; 父子互不影响
	3. 内核代表用户访问懒分配页/COW页 (read/write系统调用) 同样正确
	4. 性能: 占用8MB的进程做fork的耗时 (可以用 make run PROG=test_6 EAGER_FORK=1 对照基础版本的复制方式)
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	if (cond) {
		fprintf(STDOUT, "[ ok ] %s\n", what);
	} else {
		fprintf(STDOUT, "[FAIL] %s\n", what);
		fails++;
	}
}

#define NPAGE 100
#define BENCH_PAGES 2048   // 8MB

static memstat_t stat(void)
{
	memstat_t st;
	sys_memstat(&st);
	return st;
}

/* 实际占用了多少个用户页 (空闲页数的减少量) */
static int used(memstat_t before, memstat_t after)
{
	return (int)before.free_user_pages - (int)after.free_user_pages;
}

void main(int argc, char *argv[])
{
	memstat_t s0, s1, s2;

	/* 1. 懒分配: 堆 */
	uint64 top = sys_brk(0);
	uint64 heap_start = (top + PGSIZE - 1) / PGSIZE * PGSIZE;   // 页对齐, 这样每个下标对应一个整页
	s0 = stat();
	check(sys_brk(heap_start + NPAGE * PGSIZE) == heap_start + NPAGE * PGSIZE, "brk grows the heap by 100 pages");
	s1 = stat();
	check(used(s0, s1) == 0 && s1.lazy_faults == s0.lazy_faults, "brk itself allocates no physical page (lazy)");

	uint8 *heap = (uint8*)heap_start;
	for (int i = 0; i < NPAGE; i++)
		heap[i * PGSIZE] = (uint8)(i + 1);
	s2 = stat();
	check(used(s1, s2) == NPAGE, "touching 100 pages allocates exactly 100 pages");
	check(s2.lazy_faults - s1.lazy_faults == NPAGE, "100 lazy faults counted");
	check(heap[5 * PGSIZE + 7] == 0, "untouched bytes of a lazily allocated page are zero");

	/* 1b. 懒分配: mmap */
	s0 = stat();
	uint8 *map = (uint8*)sys_mmap(0, 64 * PGSIZE);
	check((uint64)map != (uint64)-1, "mmap 64 pages");
	s1 = stat();
	check(used(s0, s1) == 0, "mmap allocates no physical page (lazy)");
	map[3 * PGSIZE] = 9;
	s2 = stat();
	check(used(s1, s2) == 1 && map[3 * PGSIZE] == 9, "touching one mmap page allocates one page");

	/* 1c. 内核写入懒分配页: read(/dev/zero) -> 还没有分配的堆页 */
	uint32 fd = sys_open("/dev/zero", OPEN_READ);
	check(sys_read(fd, 3 * PGSIZE, map + 10 * PGSIZE) == 3 * PGSIZE, "kernel writes into untouched mmap pages (3 pages)");
	check(map[10 * PGSIZE] == 0 && map[12 * PGSIZE + 5] == 0, "...and they read back as zero");
	sys_close(fd);

	/* 2. 写时复制 */
	s0 = stat();
	uint32 pid = sys_fork();
	if (pid == 0) {
		// 子进程: 刚fork出来, 数据页面应该是和父进程共享的
		memstat_t c0 = stat();
		int ok = 1;
		for (int i = 0; i < NPAGE; i++)
			if (heap[i * PGSIZE] != (uint8)(i + 1))
				ok = 0;
		memstat_t c1 = stat();
		fprintf(STDOUT, ok && used(c0, c1) == 0 ? "[ ok ] child reads the parent's data without copying a page\n"
		                                       : "[FAIL] child reads the parent's data without copying a page\n");
		if (!(ok && used(c0, c1) == 0))
			sys_exit(1);

		// 子进程写10个页面: 每个页面触发一次写时复制
		// (上面的fprintf会写libc缓冲区所在的数据页, 它也要复制一次, 所以在这里重新取基准)
		c1 = stat();
		for (int i = 0; i < 10; i++)
			heap[i * PGSIZE] = 0xEE;
		memstat_t c2 = stat();
		int copied = used(c1, c2);
		fprintf(STDOUT, copied == 10 && c2.cow_faults - c1.cow_faults == 10 ?
			"[ ok ] child writing 10 pages copies exactly 10 pages (10 COW faults)\n" :
			"[FAIL] child writing 10 pages copies exactly 10 pages (10 COW faults)\n");
		sys_exit(copied == 10 ? 0 : 1);
	}
	uint32 state = 1;
	sys_wait(&state);
	check(state == 0, "child checks passed");
	s1 = stat();
	check(used(s0, s1) <= 2, "after the child exits, all its private copies are returned");

	int intact = 1;
	for (int i = 0; i < NPAGE; i++)
		if (heap[i * PGSIZE] != (uint8)(i + 1))
			intact = 0;
	check(intact, "parent's data is untouched by the child's writes");

	/* 2b. 父进程先写: 子进程仍然看到fork时刻的数据 */
	int p2c[2], c2p[2];
	sys_pipe((uint32*)p2c);
	sys_pipe((uint32*)c2p);
	heap[0] = 1;
	pid = sys_fork();
	if (pid == 0) {
		char c;
		sys_read(p2c[0], 1, &c);           // 等父进程写完
		uint8 v = heap[0];                  // 应该还是fork时的1
		sys_write(c2p[1], 1, &v);
		sys_exit(0);
	}
	heap[0] = 2;                            // 父进程先写 -> 父进程复制页面
	sys_write(p2c[1], 1, "x");
	uint8 seen = 0;
	sys_read(c2p[0], 1, &seen);
	sys_wait(&state);
	check(seen == 1 && heap[0] == 2, "parent writes first: child still sees the value at fork time");
	for (int i = 0; i < 2; i++) {
		sys_close(p2c[i]);
		sys_close(c2p[i]);
	}

	/* 3. 内核写入COW页: 子进程用read()往共享页里写 */
	fd = sys_open("/dev/zero", OPEN_READ);
	heap[20 * PGSIZE] = 55;
	pid = sys_fork();
	if (pid == 0) {
		sys_read(fd, 8, heap + 20 * PGSIZE);       // 内核代表子进程写共享页
		sys_exit(heap[20 * PGSIZE] == 0 ? 0 : 1);
	}
	sys_wait(&state);
	check(state == 0 && heap[20 * PGSIZE] == 55, "kernel write (read syscall) into a COW page does not leak into the parent");
	sys_close(fd);

	/* 3b. 内核读COW页: write(stdout) */
	heap[30 * PGSIZE] = 'o';
	heap[30 * PGSIZE + 1] = 'k';
	heap[30 * PGSIZE + 2] = '\n';
	pid = sys_fork();
	if (pid == 0) {
		sys_write(STDOUT, 3, heap + 30 * PGSIZE);
		sys_exit(0);
	}
	sys_wait(&state);

	/* 4. 性能: 8MB */
	sys_brk(heap_start);   // 先把前面的堆收回来
	uint64 big_top = heap_start;
	sys_brk(big_top + BENCH_PAGES * PGSIZE);
	for (int i = 0; i < BENCH_PAGES; i++)
		((uint8*)big_top)[i * PGSIZE] = 1;
	s0 = stat();
	uint64 t0 = rdtime();
	pid = sys_fork();
	if (pid == 0)
		sys_exit(0);
	uint64 t1 = rdtime();
	memstat_t sf = stat();
	sys_wait(&state);
	fprintf(STDOUT, "fork of a process with %d touched pages: %d us, %d user pages consumed by the fork\n",
		BENCH_PAGES, (int)((t1 - t0) / 10), used(s0, sf));

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
