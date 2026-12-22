/*
 * 来源: 本项目原创，代码审查阶段的测试。GPL v2。
 */
/*
	测试五 (Astra自己增加) 错误路径与健壮性
	1. 非法用户指针: 系统调用应返回错误, 而不是让内核崩溃
	2. 文件描述符耗尽与重复关闭
	3. 目录操作的边界: 删除非空目录 / 对目录硬链接 / 重名创建 / 已删除的工作目录 / 硬链接数的上限
	4. exec 不存在的文件 / 非ELF文件
	5. 用户态访问非法地址只会杀死自己, 不影响父进程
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

/* 给同一个文件不停地建硬链接, 直到失败 */
static void many_links(void)
{
	char p[] = "/links/000";
	int made = 0;
	file_stat_t st = {0};
	uint32 fd = sys_open("/many", OPEN_CREATE | OPEN_WRITE);
	sys_mkdir("/links");
	for (int i = 0; i < 2000; i++, made++) {
		p[7] = 'A' + i / 100, p[8] = '0' + i / 10 % 10, p[9] = '0' + i % 10;
		if (sys_link("/many", p) != 0)
			break;
	}
	sys_fstat(fd, &st);
	check(made < 2000 && st.nlink == made + 1, "too many hard links to one file: link fails");
	sys_close(fd);
	for (int i = 0; i < made; i++) {
		p[7] = 'A' + i / 100, p[8] = '0' + i / 10 % 10, p[9] = '0' + i % 10;
		sys_unlink(p);
	}
	check(sys_unlink("/links") == 0 && sys_unlink("/many") == 0, "the file is intact and can be removed");
}

void main(int argc, char *argv[])
{
	char *bad = (char*)0x7000000000ul;        // 没有映射的用户地址
	char *kernel_addr = (char*)0x80200000ul;  // 内核地址, 用户不可访问
	uint32 fd, fds[16];
	char path[16];

	/* 1. 非法指针 */
	check(sys_open(bad, OPEN_READ) == (uint32)-1, "open(unmapped path) fails");
	check(sys_open(kernel_addr, OPEN_READ) == (uint32)-1, "open(kernel path) fails");
	check(sys_mkdir(bad) == (uint32)-1, "mkdir(unmapped path) fails");
	check(sys_write(STDOUT, 16, bad) != 16, "write(unmapped buffer) does not succeed");
	check(sys_read(STDIN + 0, 0, bad) == 0, "read 0 bytes ok");
	check(sys_wait((uint32*)bad) == (uint32)-1, "wait(unmapped addr) fails");

	/* 2. 文件描述符 */
	check(sys_close(100) == (uint32)-1, "close(out of range fd) fails");
	check(sys_close(9) == (uint32)-1, "close(unopened fd) fails");
	int n = 0;
	for (; n < 16; n++) {
		fds[n] = sys_open("/", OPEN_READ);
		if (fds[n] == (uint32)-1)
			break;
	}
	check(n == N_OPEN_FILE_PER_PROC - 3, "fd table holds exactly 10 files (3 already used)");
	for (int i = 0; i < n; i++)
		sys_close(fds[i]);
	check(sys_close(fds[0]) == (uint32)-1, "double close fails");

	/* 3. 目录边界 */
	check(sys_mkdir("/boundary") == 0, "mkdir /boundary");
	check(sys_mkdir("/boundary") == (uint32)-1, "mkdir existing dir fails");
	check(sys_mkdir("/no_such/sub") == (uint32)-1, "mkdir under missing parent fails");
	fd = sys_open("/boundary/f.txt", OPEN_CREATE | OPEN_WRITE | OPEN_READ);
	check(fd != (uint32)-1, "create /boundary/f.txt");
	sys_close(fd);
	check(sys_unlink("/boundary") == (uint32)-1, "unlink non-empty dir fails");
	check(sys_link("/boundary", "/boundary2") == (uint32)-1, "hard link to dir fails");
	check(sys_unlink("/boundary/.") == (uint32)-1, "unlink '.' fails");
	check(sys_chdir("/boundary/f.txt") == (uint32)-1, "chdir to file fails");
	check(sys_open("/boundary", OPEN_WRITE) == (uint32)-1, "open dir for writing fails");
	check(sys_open("/dev/stdout", OPEN_READ) == (uint32)-1, "open /dev/stdout for reading fails");
	check(sys_unlink("/boundary/f.txt") == 0, "unlink /boundary/f.txt");
	check(sys_unlink("/boundary") == 0, "unlink empty /boundary");
	check(sys_open("/boundary", OPEN_READ) == (uint32)-1, "/boundary is gone");

	/* 在已经删除的目录里不能再创建任何东西 (否则新文件成为没有目录项指向的孤儿inode) */
	check(sys_mkdir("/gone") == 0 && sys_chdir("/gone") == 0, "mkdir and chdir /gone");
	check(sys_unlink("/gone") == 0, "unlink the current directory /gone");
	check(sys_open("x", OPEN_CREATE | OPEN_WRITE) == (uint32)-1, "create a file in the removed directory fails");
	check(sys_mkdir("d") == (uint32)-1, "mkdir in the removed directory fails");
	check(sys_link("/bin/echo", "e") == (uint32)-1, "link into the removed directory fails");
	check(sys_chdir("/") == 0, "chdir / afterwards");

	/* 工作目录和它的父目录都被删除: 它的".."指向已经释放的inode, 不能再使用 */
	char cwd[MAXLEN_STR + 1];
	sys_mkdir("/gone");
	sys_mkdir("/gone/sub");
	check(sys_chdir("/gone/sub") == 0 && sys_unlink("/gone/sub") == 0 && sys_unlink("/gone") == 0,
	      "remove the current directory and its parent");
	check(sys_getcwd(cwd, sizeof(cwd)) < 0, "getcwd fails there");
	check(sys_open("..", OPEN_READ) == (uint32)-1, "opening .. fails there");
	sys_chdir("/");

	/* 写入时用户地址不可读: 什么都没有写进去, 也不能占用数据块 */
	statfs_t before, after;
	fd = sys_open("/badwrite", OPEN_CREATE | OPEN_WRITE);
	sys_statfs(&before);
	check(sys_write(fd, 10, bad) == 0, "write(unmapped buffer) to a file writes nothing");
	sys_statfs(&after);
	check(before.free_blocks == after.free_blocks, "and allocates no block");
	sys_close(fd);
	sys_unlink("/badwrite");

	/* 硬链接数在磁盘上是16位: 到上限时失败, 不能溢出成0 */
	many_links();

	/* 一级名字最长59字节 (目录项的名字字段60字节, 最后一个留给'\0'); 更长的名字拒绝, 而不是截断后使用 */
	char longname[64];
	longname[0] = '/';
	for (int i = 1; i <= 60; i++)
		longname[i] = 'a';
	longname[61] = 0;
	check(sys_open(longname, OPEN_CREATE | OPEN_WRITE) == (uint32)-1, "create a 60-byte name fails");
	longname[60] = 0;
	fd = sys_open(longname, OPEN_CREATE | OPEN_WRITE);
	check(fd != (uint32)-1, "create a 59-byte name works");
	sys_close(fd);
	check(sys_unlink(longname) == 0, "unlink the 59-byte name");
	for (int i = 0; i < 14; i++)
		path[i] = 'a';
	path[14] = '\0';
	check(sys_open(path, OPEN_READ) == (uint32)-1, "open missing relative path fails");

	/* 4. exec 失败不影响调用者 */
	char *args[] = {"x", 0};
	check(sys_exec("/no_such_program", args) == (uint32)-1, "exec missing file fails");
	check(sys_exec("/dev", args) == (uint32)-1, "exec directory fails");
	fd = sys_open("/rubbish", OPEN_CREATE | OPEN_WRITE);
	sys_write(fd, 8, "not-elf!");
	sys_close(fd);
	check(sys_exec("/rubbish", args) == (uint32)-1, "exec non-ELF file fails");
	sys_unlink("/rubbish");

	/* mv的源和目标是同一个文件(写法不同)时什么都不做, 不能先把目标删掉 */
	fd = sys_open("/mv_same", OPEN_CREATE | OPEN_WRITE);
	sys_write(fd, 4, "keep");
	sys_close(fd);
	if (sys_fork() == 0) {
		char *mv[] = {"mv", "/mv_same", "//mv_same", 0};
		sys_exec("/bin/mv", mv);
		sys_exit(127);
	}
	uint32 mv_state = 1;
	sys_wait(&mv_state);
	fd = sys_open("/mv_same", OPEN_READ);
	check(mv_state == 0 && fd != (uint32)-1, "mv onto the same file keeps it");
	sys_close(fd);
	sys_unlink("/mv_same");

	/* 5. 子进程非法访问内存只会杀死它自己 */
	uint32 pid = sys_fork();
	if (pid == 0) {
		*(volatile int*)bad = 1;
		sys_exit(0); // 不应该执行到这里
	}
	uint32 state = 0;
	sys_wait(&state);
	check(state != 0, "child killed by illegal access, parent still alive");

	/* 6. 内存系统调用的边界 */
	uint64 top = sys_brk(0);
	check(sys_brk(0x1000) == (uint64)-1, "brk below the program image fails");
	check(sys_brk(top + 2 * PGSIZE) == top + 2 * PGSIZE, "brk grows the heap");
	check(sys_brk(top) == top, "brk shrinks back");
	check(sys_mmap(MMAP_BEGIN + 1, PGSIZE) == (uint64)-1, "mmap unaligned start fails");
	int mapped = 0;
	for (int i = 0; i < 400; i++) { // 隔页映射, 区域无法合并, 节点仓库迟早耗尽
		if (sys_mmap(MMAP_BEGIN + (uint64)i * 2 * PGSIZE, PGSIZE) == (uint64)-1)
			break;
		mapped++;
	}
	check(mapped > 0 && mapped < 400, "mmap region exhaustion returns an error instead of panicking");
	for (int i = 0; i < mapped; i++)
		sys_munmap(MMAP_BEGIN + (uint64)i * 2 * PGSIZE, PGSIZE);

	/* 7. 物理内存耗尽时返回错误而不是panic, 并且失败的映射会被完整撤销 */
	check(sys_mmap(0, 40000ul * PGSIZE) == (uint64)-1, "mmap more than physical memory fails");
	check(sys_brk(top + 40000ul * PGSIZE) == (uint64)-1, "brk beyond physical memory fails");
	check(sys_brk(0) == top, "heap top unchanged after failed brk");
	pid = sys_fork();
	if (pid == 0)
		sys_exit(0);
	state = 1;
	sys_wait(&state);
	check(state == 0, "fork still works after the failures (no leaked pages)");

	fprintf(STDOUT, fails == 0 ? "all checks passed\n" : "%d checks failed\n", fails);
	sys_exit(fails == 0 ? 0 : 1);
}
