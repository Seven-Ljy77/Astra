/*
 * 来源: 本项目原创，拓展十的测试。GPL v2。
 */
/*
	测试十六 (Astra拓展十) 内存耗尽时内核不panic
	内核页只有1024个, 页表、trapframe、管道、磁盘缓冲区都从这里分配; 用户页约3万个。
	原来任何一种用完都会让内核panic, 普通用户程序就能做到 (例如多个进程稀疏地访问堆: 每访问一个新的2MB区间就要一个页表页)。
	1. 先读写一个2MB的文件, 让磁盘缓冲区占住几百个内核页
	2. 父进程稀疏地访问堆, 页表变大; 不断fork (每个子进程都要复制一份页表), 直到fork返回-1
	   - fork是因为内存不足而失败, 不是因为进程数达到上限
	   - 磁盘缓冲区的页面被交还了 (否则fork会更早失败)
	3. 内核页耗尽时, 子进程再稀疏地访问新的堆区间: 申请不到页表页的进程被终止(退出码-1), 其余正常结束
	4. 用户页耗尽: 两个子进程各自访问60%的空闲用户页, 至少一个被终止
	5. 全部结束以后: 用户页一个不少地归还, fork + exec照常工作
	6. 磁盘缓冲区超出内核页的部分借用空闲的用户页: 8MB的文件写完再读几乎不读磁盘;
	   子进程要用掉几乎全部用户页时, 借出的页归还, 文件内容不受影响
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

#define MB (1024ul * 1024)
#define MAX_CHILD 32

static memstat_t stat(void)
{
	memstat_t st;
	sys_memstat(&st);
	return st;
}

/* 把堆扩大len字节, 每隔2MB访问一个字节: 每次访问需要一个新的页表页 (内核页) 和一个用户页 */
static int sparse_touch(uint64 len)
{
	uint64 base = sys_brk(0);
	if (sys_brk(base + len) == (uint64)-1)
		return -1;
	for (uint64 off = 0; off < len; off += 2 * MB)
		*(volatile char *)(base + off) = 1;
	return 0;
}

static char buf[4096];

#define BIG_BLOCKS 2048

/* 把/oom_big读一遍, 每块开头应当是它的块号 */
static int read_big(void)
{
	uint32 fd = sys_open("/oom_big", OPEN_READ);
	int ok = fd != (uint32)-1;
	for (int i = 0; i < BIG_BLOCKS && ok; i++)
		ok = sys_read(fd, sizeof(buf), buf) == sizeof(buf) && *(int *)buf == i;
	sys_close(fd);
	return ok;
}

void main(int argc, char *argv[])
{
	memstat_t s0 = stat();
	fprintf(STDOUT, "free kernel pages %d of %d, free user pages %d of %d\n",
		s0.free_kernel_pages, s0.total_kernel_pages, s0.free_user_pages, s0.total_user_pages);

	/* 1. 磁盘缓冲区占住内核页 */
	uint32 fd = sys_open("/oom_fill", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < 512; i++)
		sys_write(fd, sizeof(buf), buf);
	sys_close(fd);
	fd = sys_open("/oom_fill", OPEN_READ);
	while (sys_read(fd, sizeof(buf), buf) == sizeof(buf))
		;
	sys_close(fd);
	memstat_t s1 = stat();
	fprintf(STDOUT, "after reading a 2MB file: free kernel pages %d\n", s1.free_kernel_pages);
	check(s0.free_kernel_pages - s1.free_kernel_pages >= 200, "the buffer cache holds at least 200 kernel pages");

	/* 2. 父进程的页表变大, 然后不断fork */
	check(sparse_touch(60 * MB) == 0, "parent touches its heap every 2MB (60MB)");
	memstat_t s2 = stat();
	fprintf(STDOUT, "parent page tables: about %d kernel pages\n", (int)s1.free_kernel_pages - (int)s2.free_kernel_pages);

	uint32 go[2];
	sys_pipe(go);
	int nchild = 0, pids[MAX_CHILD];
	while (nchild < MAX_CHILD) {
		int pid = sys_fork();
		if (pid < 0)
			break;
		if (pid == 0) {
			/* 子进程: 等父进程的信号, 然后稀疏地访问一段新的堆 */
			char c;
			sys_close(go[1]);
			sys_read(go[0], 1, &c);
			if (sparse_touch(40 * MB) < 0)
				sys_exit(2);
			/*
				先不退出, 继续占着页表: 让所有子进程同时持有内存。否则先完成的子进程退出时归还页表,
				后面的子进程又够用了, 内存是否耗尽取决于调度的先后 (调度器按实际运行时间记账之后,
				子进程常常一口气跑完, 被终止的子进程曾经降到0个)
			*/
			sys_sleep(5);
			sys_exit(0);
		}
		pids[nchild++] = pid;
	}
	memstat_t s3 = stat();
	fprintf(STDOUT, "fork failed after %d children, free kernel pages %d\n", nchild, s3.free_kernel_pages);
	check(nchild > 0 && nchild < MAX_CHILD - 6, "fork returns -1 when kernel pages run out (not the process limit)");
	/* 每个子进程至少复制一份父进程的页表; 用掉的内核页比fork之前空闲的还多, 多出来的只能来自磁盘缓冲区 */
	int per_child = (int)s1.free_kernel_pages - (int)s2.free_kernel_pages;
	check(per_child * nchild > (int)s2.free_kernel_pages + 100, "the buffer cache gave back pages under memory pressure");

	/* 3. 内存耗尽时的缺页: 只终止申请不到内存的进程 */
	sys_close(go[0]);
	/*
		这时可能只剩几个内核页, 同时放行的话有可能谁也不够用 (被终止的进程要等父进程回收才归还页表)。
		先结束两个子进程, 腾出几十页, 再让一个子进程单独先运行: 它一定能完成; 剩下的不够其余子进程都用
	*/
	for (int i = 0; i < 2; i++) {
		sys_kill(pids[--nchild], SIGKILL);
		sys_waitpid(pids[nchild], NULL, 0);
	}
	sys_write(go[1], 1, "g");
	sys_sleep(2);
	for (int i = 1; i < nchild; i++)
		sys_write(go[1], 1, "g");
	sys_close(go[1]);
	int killed = 0, done = 0, other = 0;
	for (int i = 0; i < nchild; i++) {
		uint32 st = 0;
		sys_wait(&st);
		if (st == (uint32)-1)
			killed++;
		else if (st == 0)
			done++;
		else
			other++;
	}
	fprintf(STDOUT, "children: %d finished, %d killed (out of memory), %d other\n", done, killed, other);
	check(killed > 0 && other == 0, "children that cannot get page tables are killed, the kernel keeps running");
	check(done > 0, "the other children finish normally");

	/* 4. 用户页耗尽 */
	memstat_t s4 = stat();
	uint64 each = (uint64)s4.free_user_pages * 6 / 10 * 4096;
	for (int i = 0; i < 2; i++) {
		if (sys_fork() == 0) {
			uint64 base = sys_brk(0);
			if (sys_brk(base + each) == (uint64)-1)
				sys_exit(2);
			for (uint64 off = 0; off < each; off += 4096)
				*(volatile char *)(base + off) = 1;
			sys_exit(0);
		}
	}
	killed = done = other = 0;
	for (int i = 0; i < 2; i++) {
		uint32 st = 0;
		sys_wait(&st);
		if (st == (uint32)-1)
			killed++;
		else if (st == 0)
			done++;
		else
			other++;
	}
	fprintf(STDOUT, "two children touching %d MB each: %d finished, %d killed\n", (int)(each / MB), done, killed);
	check(killed >= 1 && other == 0, "a child that runs out of user pages is killed, the kernel keeps running");

	/* 5. 恢复 */
	sys_unlink("/oom_fill");
	memstat_t s5 = stat();
	fprintf(STDOUT, "afterwards: free kernel pages %d, free user pages %d\n", s5.free_kernel_pages, s5.free_user_pages);
	check(s5.free_user_pages == s2.free_user_pages, "all user pages are returned");
	check(s5.free_kernel_pages >= s2.free_kernel_pages, "all kernel pages used by the children are returned");
	int pid = sys_fork();
	if (pid == 0) {
		char *args[] = {"echo", "fork and exec still work", 0};
		sys_exec("/bin/echo", args);
		sys_exit(1);
	}
	uint32 st = 1;
	sys_wait(&st);
	check(pid > 0 && st == 0, "fork + exec work again");

	/* 6. 缓冲区借用用户页 */
	fd = sys_open("/oom_big", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < BIG_BLOCKS; i++) {
		*(int *)buf = i;
		sys_write(fd, sizeof(buf), buf);
	}
	sys_close(fd);
	sys_sync();
	fsstat_t f0, f1;
	sys_fsstat(&f0);
	int intact = read_big();
	sys_fsstat(&f1);
	int reads = (int)(f1.disk_reads - f0.disk_reads);
	fprintf(STDOUT, "reading the 8MB file back: %d disk reads\n", reads);
	check(intact && reads < 100, "an 8MB file stays cached (more than the kernel pages could hold)");

	memstat_t s6 = stat();
	uint64 want = (uint64)s6.free_user_pages * 97 / 100 * 4096;
	if (sys_fork() == 0) {
		uint64 base = sys_brk(0);
		if (sys_brk(base + want) == (uint64)-1)
			sys_exit(2);
		for (uint64 off = 0; off < want; off += 4096)
			*(volatile char *)(base + off) = 1;
		sys_exit(0);
	}
	st = 1;
	sys_wait(&st);
	fprintf(STDOUT, "a child touching %d MB (97%% of the free user pages) ended with %d\n", (int)(want / MB), (int)st);
	check(st == 0, "the cache gives its user pages back when a process needs them");
	check(read_big(), "the file reads back correctly afterwards");
	sys_unlink("/oom_big");

	if (fails == 0)
		fprintf(STDOUT, "all checks passed\n");
	else
		fprintf(STDOUT, "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
