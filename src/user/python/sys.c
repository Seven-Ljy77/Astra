/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 */
/*
	平台层: 解释器只通过这里与外界打交道
	  Astra版: 用户库的系统调用; 宿主机版 (PY_HOST): 标准C库, 用来在Linux上开发、与CPython对比输出
*/
#include "py.h"

void mcopy(void *dst, const void *src, size_t n)
{
	char *d = dst;
	const char *s = src;
	if (d == s || n == 0)
		return;
	if (d < s || d >= s + n) {
		if ((((uintptr_t)d | (uintptr_t)s) & 7) == 0)
			for (; n >= 8; n -= 8, d += 8, s += 8)
				*(uint64_t *)d = *(const uint64_t *)s;
		while (n--)
			*d++ = *s++;
	} else {
		if ((((uintptr_t)d | (uintptr_t)s | n) & 7) == 0)
			for (; n; n -= 8)
				*(uint64_t *)(d + n - 8) = *(const uint64_t *)(s + n - 8);
		while (n--)
			d[n] = s[n];
	}
}

void mzero(void *dst, size_t n)
{
	char *d = dst;
	if (((uintptr_t)d & 7) == 0)
		for (; n >= 8; n -= 8, d += 8)
			*(volatile uint64_t *)d = 0;
	while (n--)
		*(volatile char *)d++ = 0;
}

int mcmp(const void *a, const void *b, size_t n)
{
	const unsigned char *p = a, *q = b;
	for (; n; n--, p++, q++)
		if (*p != *q)
			return *p - *q;
	return 0;
}

size_t slen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

bool seq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static volatile bool *int_flag;
static void on_interrupt(int sig)
{
	*int_flag = true;
}

#ifdef PY_HOST

#undef raise
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

void *os_heap(size_t n)
{
	void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

int os_open(const char *path, int mode)
{
	return open(path, mode == 'r' ? O_RDONLY : O_WRONLY | O_CREAT | (mode == 'w' ? O_TRUNC : O_APPEND), 0644);
}
long os_read(int fd, void *buf, size_t n) { return read(fd, buf, n); }
long os_write(int fd, const void *buf, size_t n) { return write(fd, buf, n); }
void os_close(int fd) { close(fd); }
bool os_remove(const char *path) { return unlink(path) == 0; }
int os_listdir(const char *path, void (*each)(const char *name))
{
	DIR *d = opendir(path);
	if (!d)
		return -1;
	for (struct dirent *e; (e = readdir(d));)
		each(e->d_name);
	closedir(d);
	return 0;
}
bool os_isatty(int fd) { return isatty(fd); }
uint64_t os_time_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
void os_sleep_us(uint64_t us) { usleep(us); }
void os_exit(int code) { exit(code); }
void os_catch_interrupt(volatile bool *flag)
{
	int_flag = flag;
	struct sigaction sa = {.sa_handler = on_interrupt}; // 不自动重启read, 这样input()能立刻响应Ctrl-C
	sigaction(SIGINT, &sa, NULL);
}

#else /* Astra */

/* help.h把bool定义成枚举, 与<stdbool.h>冲突, 所以这里只声明用到的几个 */
typedef unsigned int uint32;
typedef unsigned long long uint64;
typedef struct file_stat { unsigned short type, nlink; uint32 size, inode_num, offset; } file_stat_t;
typedef struct dentry { char name[60]; uint32 inode_num; } dentry_t;
#define OPEN_CREATE 0x01
#define OPEN_READ   0x02
#define OPEN_WRITE  0x04
#define OPEN_TRUNC  0x08
#define OPEN_APPEND 0x10
#define TYPE_DIVICE 2
uint64 sys_brk(uint64 new_heap_top);
uint32 sys_open(char *path, uint32 open_mode);
uint32 sys_close(uint32 fd);
uint32 sys_read(uint32 fd, uint32 len, void *addr);
uint32 sys_write(uint32 fd, uint32 len, void *addr);
uint32 sys_fstat(uint32 fd, file_stat_t *stat);
uint32 sys_get_dentries(uint32 fd, dentry_t *buf, uint32 buf_len);
uint32 sys_unlink(char *path);
uint32 sys_sleep(uint32 ntick);
void sys_exit(uint32 exit_state);
uint64 rdtime();
void (*signal(int sig, void (*handler)(int)))(int);

/* 堆是懒分配的, 但一次申请的页数不能超过空闲内存, 所以从大到小试 */
void *os_heap(size_t n)
{
	uint64 top = sys_brk(0), start = (top + 0xffff) & ~0xffffull;
	return sys_brk(start + n) == start + n ? (void *)start : NULL;
}

int os_open(const char *path, int mode)
{
	uint32 m = mode == 'r' ? OPEN_READ : OPEN_WRITE | OPEN_CREATE | (mode == 'w' ? OPEN_TRUNC : OPEN_APPEND);
	return (int)sys_open((char *)path, m);
}
long os_read(int fd, void *buf, size_t n) { return (int)sys_read(fd, (uint32)n, buf); }
long os_write(int fd, const void *buf, size_t n) { return (int)sys_write(fd, (uint32)n, (void *)buf); }
void os_close(int fd) { sys_close(fd); }
bool os_remove(const char *path) { return sys_unlink((char *)path) == 0; }
int os_listdir(const char *path, void (*each)(const char *name))
{
	uint32 fd = sys_open((char *)path, OPEN_READ);
	if (fd == (uint32)-1)
		return -1;
	/* 每次调用都从目录的开头读起, 所以缓冲区必须放得下全部目录项: 装满了就加倍重来 */
	dentry_t *de;
	uint32 n, cap = 64;
	while (1) {
		de = gc_atomic(cap * sizeof(dentry_t));
		n = sys_get_dentries(fd, de, cap * sizeof(dentry_t));
		if (n == (uint32)-1 || n < cap * sizeof(dentry_t))
			break;
		cap *= 2;
	}
	sys_close(fd);
	int total = n == (uint32)-1 ? 0 : (int)(n / sizeof(dentry_t));
	for (int i = 0; i < total; i++) {
		char name[61];
		mcopy(name, de[i].name, 60);
		name[60] = 0;
		each(name);
	}
	return total ? 0 : -1; // 目录里至少有"."; 一项也没有说明它不是目录
}
bool os_isatty(int fd)
{
	file_stat_t st;
	return sys_fstat(fd, &st) == 0 && st.type == TYPE_DIVICE;
}
uint64_t os_time_us(void) { return rdtime() / 10; } // QEMU virt的时钟是10MHz
void os_sleep_us(uint64_t us)                        // 时钟滴答是0.1秒, 短于它的部分忙等
{
	uint64_t end = os_time_us() + us;
	if (us >= 100000)
		sys_sleep((uint32)(us / 100000));
	while (os_time_us() < end && !*int_flag)
		;
}
void os_exit(int code)
{
	sys_exit(code);
	while (1)
		;
}
void os_catch_interrupt(volatile bool *flag)
{
	int_flag = flag;
	signal(2, on_interrupt);
}

/* GCC可能把结构体的复制与清零编译成对这两个函数的调用 */
void *memcpy(void *dst, const void *src, unsigned long n)
{
	mcopy(dst, src, n);
	return dst;
}

#endif

char *os_read_file(const char *path, size_t *len)
{
	int fd = os_open(path, 'r');
	if (fd < 0)
		return NULL;
	Buf b = {0};
	char *tmp = gc_atomic(4096);
	long n;
	while ((n = os_read(fd, tmp, 4096)) > 0)
		buf_put(&b, tmp, n);
	os_close(fd);
	*len = b.n;
	buf_putc(&b, 0);
	return b.s;
}

void os_abort(const char *msg)
{
	os_write(2, "python: internal error: ", 24);
	os_write(2, msg, slen(msg));
	os_write(2, "\n", 1);
	os_exit(3);
}
