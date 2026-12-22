/*
 * 来源: 本项目原创，拓展九（文件系统性能测试）。GPL v2。
 */
/*
 * fsbench: 文件系统写盘次数与耗时的对比 (Astra 拓展九)
 *
 * 分别在 FSLOG=1 (日志 + 延迟提交) 和 FSLOG=0 (每次修改直接写盘, 与基础版本相同) 的内核上运行,
 * 比较同一组工作负载的磁盘写请求数和耗时。每项结束时调用 sync, 保证修改都已经写到磁盘上。
 *   1. 以 4KB 为单位写一个 1MB 的文件
 *   2. 在一个目录里创建 100 个 100 字节的小文件
 *   3. 删除这 100 个文件和目录
 *   4. 用 gcc 编译 /home/demo/sort.c
 *   5. 写一个 8MB 的文件, 再从头读两遍 (看磁盘缓冲区能缓存多少; 可与 NO_BORROW=1 对比)
 */
#include "help.h"

static char buf[4096];
static fsstat_t s0;
static uint64 t0;

/* time寄存器: QEMU virt机器上是10MHz (内核设置了scounteren, 用户态可以读) */
static uint64 now_us(void)
{
	uint64 t;
	asm volatile("rdtime %0" : "=r"(t));
	return t / 10;
}

static void begin(void)
{
	sys_sync();
	sys_fsstat(&s0);
	t0 = now_us();
}

static void end(char *what)
{
	sys_sync();
	fsstat_t s1;
	sys_fsstat(&s1);
	fprintf(STDOUT, "%s: writes %d, reads %d, %d ms\n", what,
		(int)(s1.disk_writes - s0.disk_writes), (int)(s1.disk_reads - s0.disk_reads), (int)((now_us() - t0) / 1000));
}

static void name_of(char *path, int i)
{
	memmove(path, "/bench/f000", 12);
	path[8] = '0' + i / 100;
	path[9] = '0' + i / 10 % 10;
	path[10] = '0' + i % 10;
}

void main(int argc, char *argv[])
{
	fsstat_t st;
	sys_fsstat(&st);
	fprintf(STDOUT, "fsbench: log %s\n", st.log_enabled ? "enabled (FSLOG=1)" : "disabled (FSLOG=0)");

	begin();
	uint32 fd = sys_open("/bench_big", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < 256; i++)
		sys_write(fd, sizeof(buf), buf);
	sys_close(fd);
	end("write 1MB in 4KB writes");

	char path[16];
	begin();
	sys_mkdir("/bench");
	for (int i = 0; i < 100; i++) {
		name_of(path, i);
		fd = sys_open(path, OPEN_CREATE | OPEN_WRITE);
		if (fd == (uint32)-1) { // 建不成就停下: 否则测到的是更少文件的数据
			fprintf(STDERR, "fsbench: cannot create %s\n", path);
			sys_exit(1);
		}
		sys_write(fd, 100, buf);
		sys_close(fd);
	}
	end("create 100 small files");

	begin();
	for (int i = 0; i < 100; i++) {
		name_of(path, i);
		sys_unlink(path);
	}
	sys_unlink("/bench");
	sys_unlink("/bench_big");
	end("delete them and the 1MB file");

	begin();
	int pid = sys_fork();
	if (pid == 0) {
		char *args[] = {"gcc", "/home/demo/sort.c", "-o", "/bench_sort", 0};
		sys_exec("/usr/bin/gcc", args);
		sys_exit(1);
	}
	uint32 status = 1;
	sys_wait(&status);
	end(status == 0 ? "gcc /home/demo/sort.c" : "gcc /home/demo/sort.c (FAILED)");
	sys_unlink("/bench_sort");

	fd = sys_open("/bench_8m", OPEN_CREATE | OPEN_WRITE);
	for (int i = 0; i < 2048; i++)
		sys_write(fd, sizeof(buf), buf);
	sys_close(fd);
	sys_sync();
	begin();
	for (int round = 0; round < 2; round++) {
		fd = sys_open("/bench_8m", OPEN_READ);
		while (sys_read(fd, sizeof(buf), buf) == sizeof(buf))
			;
		sys_close(fd);
	}
	end("read an 8MB file twice");
	sys_unlink("/bench_8m");
	sys_exit(0);
}
