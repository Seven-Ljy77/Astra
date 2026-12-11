/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * sys.c: 平台层, 编译器只通过这里的几个函数与外界打交道
 *   Astra版: 使用Astra用户库的系统调用 (内存用brk扩展堆, 文件用open/read/write)
 *   宿主机版 (GCC_HOST): 使用标准C库, 方便在Linux上开发和测试
 */
#include "gcc.h"

#ifdef GCC_HOST

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

void *os_alloc(size_t n)
{
	return malloc(n);
}

char *os_read_file(const char *path, size_t *len)
{
	FILE *fp = fopen(path, "rb");
	if (!fp)
		return NULL;
	Buf b = {0};
	char tmp[4096];
	size_t n;
	while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0)
		buf_write(&b, tmp, n);
	fclose(fp);
	*len = b.len;
	buf_putc(&b, '\0');
	return b.data;
}

bool os_write_file(const char *path, const void *data, size_t len)
{
	FILE *fp = fopen(path, "wb");
	if (!fp)
		return false;
	bool ok = fwrite(data, 1, len, fp) == len;
	ok = fclose(fp) == 0 && ok;
	return ok;
}

void os_write(int fd, const void *data, size_t len)
{
	if (write(fd, data, len) < 0)
		return;
}

void os_exit(int code)
{
	exit(code);
}

uint64_t os_ticks(void)
{
	return (uint64_t)clock() * 1000 / CLOCKS_PER_SEC;
}

#else /* Astra */

/*
	Astra用户库(src/user/help.h)中的系统调用, 这里只声明用到的几个:
	help.h把bool定义成了枚举, 与<stdbool.h>冲突, 所以不直接包含它
*/
typedef unsigned int uint32;
typedef unsigned long long uint64;
typedef struct file_stat {
	unsigned short type, nlink;
	uint32 size, inode_num, offset;
} file_stat_t;
#define OPEN_CREATE 0x01
#define OPEN_READ   0x02
#define OPEN_WRITE  0x04
#define TYPE_DATA   0
uint64 sys_brk(uint64 new_heap_top);
uint32 sys_open(char *path, uint32 open_mode);
uint32 sys_close(uint32 fd);
uint32 sys_read(uint32 fd, uint32 len, void *addr);
uint32 sys_write(uint32 fd, uint32 len, void *addr);
uint32 sys_fstat(uint32 fd, file_stat_t *stat);
uint32 sys_unlink(char *path);
void   sys_exit(uint32 exit_state);
uint64 rdtime();

/* 编译器自己的内存都来自堆: 用brk把堆顶往上推 */
void *os_alloc(size_t n)
{
	uint64 top = sys_brk(0);
	uint64 new_top = top + ((n + 4095) & ~4095ul);
	if (sys_brk(new_top) != new_top)
		return NULL;
	return (void *)top;
}

char *os_read_file(const char *path, size_t *len)
{
	uint32 fd = sys_open((char *)path, OPEN_READ);
	if (fd == (uint32)-1)
		return NULL;
	file_stat_t st;
	if (sys_fstat(fd, &st) == (uint32)-1 || st.type != TYPE_DATA) {
		sys_close(fd);
		return NULL;
	}
	char *p = xalloc(st.size + 1);
	uint32 got = 0;
	while (got < st.size) {
		uint32 n = sys_read(fd, st.size - got, p + got);
		if (n == 0 || n == (uint32)-1)
			break;
		got += n;
	}
	sys_close(fd);
	p[got] = '\0';
	*len = got;
	return p;
}

/* Astra没有O_TRUNC: 先删除旧文件再创建, 达到覆盖的效果 */
bool os_write_file(const char *path, const void *data, size_t len)
{
	sys_unlink((char *)path);
	uint32 fd = sys_open((char *)path, OPEN_CREATE | OPEN_WRITE);
	if (fd == (uint32)-1)
		return false;
	size_t done = 0;
	while (done < len) {
		uint32 chunk = len - done > (1u << 20) ? (1u << 20) : (uint32)(len - done);
		uint32 n = sys_write(fd, chunk, (char *)data + done);
		if (n == 0 || n == (uint32)-1)
			break;
		done += n;
	}
	sys_close(fd);
	return done == len;
}

void os_write(int fd, const void *data, size_t len)
{
	sys_write(fd, (uint32)len, (void *)data);
}

void os_exit(int code)
{
	sys_exit(code);
	while (1)
		;
}

/* QEMU virt的时钟计数器频率是10MHz */
uint64_t os_ticks(void)
{
	return rdtime() / 10000;
}

/* GCC在优化结构体复制时可能生成对memcpy的调用, Astra的用户库里没有它 */
void *memcpy(void *dst, const void *src, unsigned long n)
{
	mcopy(dst, src, n);
	return dst;
}

#endif
