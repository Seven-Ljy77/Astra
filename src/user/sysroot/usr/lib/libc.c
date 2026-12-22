/*
 * libc.c: Astra gcc 的C标准库 (Astra拓展, 本项目自行编写)
 *
 * gcc 每次编译程序时都会把这个文件一起编译进去 (除非 -nostdlib)。它只用 Astra gcc 支持的C子集写成,
 * 也能被宿主机上真正的 riscv64 gcc 编译 (用于对比测试)。
 *
 * 内容:
 *   - 程序启动: __libc_start_main (crt0.s的_start调用它)
 *   - 系统调用包装: read/write/open/fork/execv/wait/pipe/... (参数顺序按POSIX, 内部转换成Astra的约定)
 *   - 内存分配: malloc/free/calloc/realloc (K&R《C程序设计语言》8.7节的空闲链表算法, 用brk扩展堆)
 *   - 字符串与字符分类: string.h / ctype.h
 *   - 带缓冲的标准输入输出: FILE、printf/scanf 系列
 *   - 浮点数与十进制字符串的互相转换 (用大整数计算, 结果完全准确): strtod、printf的 %f %e %g %a
 *   - 其他: strtol、qsort、rand、atexit、signal、assert
 */
#include <astra.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int errno;

/* ================= 系统调用包装 ================= */

/* Astra的系统调用失败时返回-1 (有的以32位返回, 所以按int判断) */
static int sys_ret(long r, int err)
{
	if ((int)r < 0) {
		errno = err;
		return -1;
	}
	return (int)r;
}

ssize_t read(int fd, void *buf, size_t n)
{
	return sys_ret(__syscall(SYS_read, fd, (long)n, buf), EIO);   /* Astra: read(fd, len, addr) */
}

ssize_t write(int fd, const void *buf, size_t n)
{
	return sys_ret(__syscall(SYS_write, fd, (long)n, buf), EIO);
}

int close(int fd)
{
	return sys_ret(__syscall(SYS_close, fd), EBADF);
}

struct astra_stat {
	unsigned short type;
	unsigned short nlink;
	unsigned int size;
	unsigned int inode_num;
	unsigned int offset;
};

off_t lseek(int fd, off_t offset, int whence)
{
	struct astra_stat st;
	long base = 0;
	if ((int)__syscall(SYS_fstat, fd, &st) < 0)
		return sys_ret(-1, EBADF);
	if (whence == SEEK_CUR)
		base = st.offset;
	else if (whence == SEEK_END)
		base = st.size;
	else if (whence != SEEK_SET)
		return sys_ret(-1, EINVAL);
	long pos = base + offset;
	if (pos < 0)
		return sys_ret(-1, EINVAL);
	return sys_ret(__syscall(SYS_lseek, fd, pos, 0), EINVAL);   /* LSEEK_SET */
}

int dup(int fd)
{
	return sys_ret(__syscall(SYS_dup, fd), EBADF);
}

int dup2(int oldfd, int newfd)
{
	return sys_ret(__syscall(SYS_dup2, oldfd, newfd), EBADF);
}

int pipe(int fds[2])
{
	unsigned int f[2];
	int r = sys_ret(__syscall(SYS_pipe, f), EIO);
	if (r == 0) {
		fds[0] = (int)f[0];
		fds[1] = (int)f[1];
	}
	return r;
}

int unlink(const char *path)
{
	return sys_ret(__syscall(SYS_unlink, path), ENOENT);
}

int link(const char *oldpath, const char *newpath)
{
	return sys_ret(__syscall(SYS_link, oldpath, newpath), ENOENT);
}

int chdir(const char *path)
{
	return sys_ret(__syscall(SYS_chdir, path), ENOENT);
}

char *getcwd(char *buf, size_t size)
{
	if (sys_ret(__syscall(SYS_getcwd, buf, (long)size), EINVAL) < 0)
		return NULL;
	return buf;
}

int mkdir(const char *path, int mode)
{
	(void)mode;
	return sys_ret(__syscall(SYS_mkdir, path), EEXIST);
}

int stat(const char *path, struct stat *st)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	int r = fstat(fd, st);
	close(fd);
	return r;
}

int fstat(int fd, struct stat *st)
{
	struct astra_stat s;
	if (sys_ret(__syscall(SYS_fstat, fd, &s), EBADF) < 0)
		return -1;
	st->st_mode = s.type == 1 ? S_IFDIR : S_IFREG;
	st->st_nlink = s.nlink;
	st->st_size = s.size;
	st->st_ino = (int)s.inode_num;
	return 0;
}

/*
	open: 把POSIX的标志转换成Astra的打开模式
*/
int open(const char *path, int flags, ...)
{
	int acc = flags & 3;
	int mode = 0;
	if (acc == O_RDONLY || acc == O_RDWR)
		mode |= 2;   /* OPEN_READ */
	if (acc == O_WRONLY || acc == O_RDWR)
		mode |= 4;   /* OPEN_WRITE */
	if ((flags & O_TRUNC) && acc != O_RDONLY)
		mode |= 8;   /* OPEN_TRUNC */
	if (flags & O_APPEND)
		mode |= 16;  /* OPEN_APPEND */
	if (flags & O_CREAT)
		mode |= 1;   /* OPEN_CREATE */
	return sys_ret(__syscall(SYS_open, path, mode), ENOENT);
}

int creat(const char *path, int mode)
{
	(void)mode;
	return open(path, O_WRONLY | O_CREAT | O_TRUNC);
}

pid_t fork(void)
{
	fflush(NULL);   /* 否则缓冲区里还没输出的内容会被父子进程各输出一次 */
	return sys_ret(__syscall(SYS_fork), ENOMEM);
}

int execv(const char *path, char *const argv[])
{
	fflush(NULL);
	return sys_ret(__syscall(SYS_exec, path, argv), ENOENT);
}

/* 不含'/'的命令名依次在/bin、/sbin、/usr/bin、/test和当前目录中查找 (与sh相同) */
int execvp(const char *file, char *const argv[])
{
	if (strchr(file, '/'))
		return execv(file, argv);
	static const char *dirs[] = {"/bin", "/sbin", "/usr/bin", "/test"};
	char path[128];
	for (int i = 0; i < (int)(sizeof(dirs) / sizeof(dirs[0])); i++) {
		if (strlen(dirs[i]) + strlen(file) + 2 > sizeof(path))
			continue;
		strcpy(path, dirs[i]);
		strcat(path, "/");
		strcat(path, file);
		execv(path, argv);
	}
	return execv(file, argv);
}

pid_t getpid(void)
{
	return (pid_t)__syscall(SYS_getpid);
}

pid_t wait(int *status)
{
	unsigned int st = 0;
	int r = sys_ret(__syscall(SYS_wait, &st), ECHILD);
	if (r >= 0 && status)
		*status = (int)st;
	return r;
}

pid_t waitpid(pid_t pid, int *status, int options)
{
	unsigned int st = 0;
	int r = sys_ret(__syscall(SYS_waitpid, pid, &st, options), ECHILD);
	if (r > 0 && status)
		*status = (int)st;
	return r;
}

/* Astra的时钟滴答是0.1秒 */
unsigned int sleep(unsigned int seconds)
{
	__syscall(SYS_sleep, (long)seconds * 10);
	return 0;
}

int usleep(unsigned long usec)
{
	long ticks = (long)(usec / 100000);
	if (ticks == 0 && usec)
		ticks = 1;
	__syscall(SYS_sleep, ticks);
	return 0;
}

int sleep_ticks(int n)
{
	return (int)__syscall(SYS_sleep, n);
}

long uptime(void)
{
	return __syscall(SYS_uptime);
}

int consmode(int raw)
{
	return (int)__syscall(SYS_consmode, raw);
}

int getdents(int fd, struct dirent *buf, int max)
{
	int n = sys_ret(__syscall(SYS_get_dentries, fd, buf, (long)max * (long)sizeof(struct dirent)), EBADF);
	return n < 0 ? -1 : n / (int)sizeof(struct dirent);
}

void _exit(int status)
{
	__syscall(SYS_exit, status);
	for (;;)
		;
}

void _Exit(int status)
{
	_exit(status);
}

double difftime(time_t end, time_t start)
{
	return (double)(end - start);
}

time_t time(time_t *t)
{
	time_t now = uptime() / 10;
	if (t)
		*t = now;
	return now;
}

clock_t clock(void)
{
	return uptime();
}

/* ================= 信号 ================= */

void __sigreturn(void);   /* crt0.s */

sighandler_t signal(int sig, sighandler_t handler)
{
	return (sighandler_t)__syscall(SYS_signal, sig, handler, __sigreturn);
}

int kill(int pid, int sig)
{
	return sys_ret(__syscall(SYS_kill, pid, sig), EPERM);
}

int raise(int sig)
{
	return kill(getpid(), sig);
}

/* ================= 内存分配 ================= */

/*
	K&R的空闲链表分配器: 空闲块按地址排序成环形链表, 分配时首次适配并切分,
	释放时插回链表并与相邻的空闲块合并; 不够时用brk向内核要更多的堆空间
*/
typedef struct header {
	struct header *next;
	size_t units;          /* 块的大小, 以header为单位 (包括header自己) */
} Header;

static Header base_block;
static Header *freep;

void *sbrk(long increment)
{
	static char *brk_top;
	if (!brk_top)
		brk_top = (char *)__syscall(SYS_brk, 0);
	char *old = brk_top;
	if (increment == 0)
		return old;
	char *want = old + increment;
	if ((char *)__syscall(SYS_brk, want) != want) {
		errno = ENOMEM;
		return (void *)-1;
	}
	brk_top = want;
	return old;
}

static Header *morecore(size_t units)
{
	if (units < 1024)
		units = 1024;
	char *p = sbrk((long)(units * sizeof(Header)));
	if (p == (char *)-1)
		return NULL;
	Header *h = (Header *)p;
	h->units = units;
	free(h + 1);
	return freep;
}

void *malloc(size_t size)
{
	if (size == 0)
		size = 1;
	size_t units = (size + sizeof(Header) - 1) / sizeof(Header) + 1;
	if (!freep) {
		base_block.next = &base_block;
		base_block.units = 0;
		freep = &base_block;
	}
	Header *prev = freep;
	for (Header *p = prev->next;; prev = p, p = p->next) {
		if (p->units >= units) {
			if (p->units == units) {
				prev->next = p->next;
			} else {
				/* 从块的尾部切下需要的部分 */
				p->units -= units;
				p += p->units;
				p->units = units;
			}
			freep = prev;
			return p + 1;
		}
		if (p == freep) {
			p = morecore(units);
			if (!p) {
				errno = ENOMEM;
				return NULL;
			}
		}
	}
}

void free(void *ptr)
{
	if (!ptr)
		return;
	Header *bp = (Header *)ptr - 1;
	Header *p = freep;
	/* 找到插入位置: p < bp < p->next (或者在环的首尾交界处) */
	while (!(bp > p && bp < p->next)) {
		if (p >= p->next && (bp > p || bp < p->next))
			break;
		p = p->next;
	}
	if (bp + bp->units == p->next) {       /* 与后一块合并 */
		bp->units += p->next->units;
		bp->next = p->next->next;
	} else {
		bp->next = p->next;
	}
	if (p + p->units == bp) {               /* 与前一块合并 */
		p->units += bp->units;
		p->next = bp->next;
	} else {
		p->next = bp;
	}
	freep = p;
}

void *calloc(size_t n, size_t size)
{
	if (size && n > (size_t)-1 / size)
		return NULL;
	void *p = malloc(n * size);
	if (p)
		memset(p, 0, n * size);
	return p;
}

void *realloc(void *ptr, size_t size)
{
	if (!ptr)
		return malloc(size);
	if (size == 0) {
		free(ptr);
		return NULL;
	}
	Header *h = (Header *)ptr - 1;
	size_t old = (h->units - 1) * sizeof(Header);
	if (old >= size)
		return ptr;
	void *q = malloc(size);
	if (!q)
		return NULL;
	memcpy(q, ptr, old);
	free(ptr);
	return q;
}

/* ================= 字符串 ================= */

void *memcpy(void *dst, const void *src, size_t n)
{
	char *d = dst;
	const char *s = src;
	/* 都按8字节对齐时一次复制8字节 */
	if ((((unsigned long)d | (unsigned long)s) & 7) == 0) {
		while (n >= 8) {
			*(long *)d = *(const long *)s;
			d += 8;
			s += 8;
			n -= 8;
		}
	}
	while (n--)
		*d++ = *s++;
	return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
	char *d = dst;
	const char *s = src;
	if (d == s || n == 0)
		return dst;
	if (d < s || d >= s + n)
		return memcpy(dst, src, n);
	d += n;
	s += n;
	while (n--)
		*--d = *--s;
	return dst;
}

void *memset(void *dst, int c, size_t n)
{
	unsigned char *d = dst;
	while (n--)
		*d++ = (unsigned char)c;
	return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const unsigned char *x = a;
	const unsigned char *y = b;
	for (size_t i = 0; i < n; i++)
		if (x[i] != y[i])
			return x[i] - y[i];
	return 0;
}

void *memchr(const void *s, int c, size_t n)
{
	const unsigned char *p = s;
	for (size_t i = 0; i < n; i++)
		if (p[i] == (unsigned char)c)
			return (void *)(p + i);
	return NULL;
}

size_t strlen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

char *strcpy(char *dst, const char *src)
{
	char *d = dst;
	while ((*d++ = *src++))
		;
	return dst;
}

char *strncpy(char *dst, const char *src, size_t n)
{
	size_t i = 0;
	for (; i < n && src[i]; i++)
		dst[i] = src[i];
	for (; i < n; i++)
		dst[i] = 0;
	return dst;
}

char *strcat(char *dst, const char *src)
{
	strcpy(dst + strlen(dst), src);
	return dst;
}

char *strncat(char *dst, const char *src, size_t n)
{
	char *d = dst + strlen(dst);
	while (n-- && *src)
		*d++ = *src++;
	*d = 0;
	return dst;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
	for (; n; n--, a++, b++) {
		if (*a != *b)
			return (unsigned char)*a - (unsigned char)*b;
		if (!*a)
			return 0;
	}
	return 0;
}

char *strchr(const char *s, int c)
{
	for (;; s++) {
		if (*s == (char)c)
			return (char *)s;
		if (!*s)
			return NULL;
	}
}

char *strrchr(const char *s, int c)
{
	const char *last = NULL;
	for (;; s++) {
		if (*s == (char)c)
			last = s;
		if (!*s)
			return (char *)last;
	}
}

char *strstr(const char *h, const char *n)
{
	size_t len = strlen(n);
	if (len == 0)
		return (char *)h;
	for (; *h; h++)
		if (*h == *n && strncmp(h, n, len) == 0)
			return (char *)h;
	return NULL;
}

char *strdup(const char *s)
{
	size_t n = strlen(s) + 1;
	char *p = malloc(n);
	if (p)
		memcpy(p, s, n);
	return p;
}

size_t strspn(const char *s, const char *accept)
{
	size_t n = 0;
	while (s[n] && strchr(accept, s[n]))
		n++;
	return n;
}

size_t strcspn(const char *s, const char *reject)
{
	size_t n = 0;
	while (s[n] && !strchr(reject, s[n]))
		n++;
	return n;
}

char *strtok(char *s, const char *delim)
{
	static char *next;
	if (s)
		next = s;
	if (!next)
		return NULL;
	next += strspn(next, delim);
	if (!*next) {
		next = NULL;
		return NULL;
	}
	char *tok = next;
	next += strcspn(next, delim);
	if (*next)
		*next++ = 0;
	else
		next = NULL;
	return tok;
}

char *strerror(int errnum)
{
	switch (errnum) {
	case 0: return "Success";
	case EPERM: return "Operation not permitted";
	case ENOENT: return "No such file or directory";
	case EIO: return "Input/output error";
	case EBADF: return "Bad file descriptor";
	case ECHILD: return "No child processes";
	case ENOMEM: return "Out of memory";
	case EEXIST: return "File exists";
	case ENOTDIR: return "Not a directory";
	case EINVAL: return "Invalid argument";
	case ERANGE: return "Numerical result out of range";
	}
	return "Unknown error";
}

/* ================= 字符分类 ================= */

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
int isprint(int c) { return c >= 32 && c < 127; }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int ispunct(int c) { return isprint(c) && !isalnum(c) && c != ' '; }
int toupper(int c) { return islower(c) ? c - 'a' + 'A' : c; }
int tolower(int c) { return isupper(c) ? c - 'A' + 'a' : c; }

/* ================= 数字转换 ================= */

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }

static int digit_value(int c)
{
	if (isdigit(c))
		return c - '0';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'Z')
		return c - 'A' + 10;
	return 99;
}

unsigned long strtoul(const char *s, char **end, int base)
{
	const char *p = s;
	while (isspace(*p))
		p++;
	int neg = 0;
	if (*p == '+' || *p == '-')
		neg = *p++ == '-';
	if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && digit_value(p[2]) < 16) {
		p += 2;
		base = 16;
	} else if (base == 0 && p[0] == '0') {
		base = 8;
	} else if (base == 0) {
		base = 10;
	}
	unsigned long v = 0;
	const char *start = p;
	while (digit_value(*p) < base) {
		v = v * base + digit_value(*p);
		p++;
	}
	if (end)
		*end = (char *)(p == start ? s : p);
	return neg ? -v : v;
}

long strtol(const char *s, char **end, int base)
{
	return (long)strtoul(s, end, base);
}

/* ---------------- 字符串 -> 浮点数 ----------------
	与编译器处理浮点常量的方法相同 (src/user/gcc/float.c): 把十进制数写成两个大整数的商 N / M,
	用长除法求出前64位, 再根据余数做唯一一次舍入, 所以总是得到最接近的double (或float) */

#define BIG_DIGITS 800   /* 能影响舍入的十进制数字不超过768位, 更多的只看是否为0 */
#define BIG_WORDS 100

typedef struct {
	int n;
	unsigned w[BIG_WORDS];   /* 低位在前, 最高的字非0 */
} Big;

static void big_muladd(Big *b, unsigned m, unsigned a)
{
	unsigned long carry = a;
	for (int i = 0; i < b->n; i++) {
		carry += (unsigned long)b->w[i] * m;
		b->w[i] = (unsigned)carry;
		carry >>= 32;
	}
	if (carry)
		b->w[b->n++] = (unsigned)carry;
}

static int big_bits(Big *b)
{
	int bits = b->n * 32;
	for (unsigned top = b->w[b->n - 1]; !(top >> 31); top <<= 1)
		bits--;
	return bits;
}

static void big_shl(Big *b, int s)
{
	int words = s / 32, bits = s % 32;
	b->w[b->n] = 0;
	for (int i = b->n + words; i >= 0; i--) {
		unsigned hi = i >= words ? b->w[i - words] : 0;
		unsigned lo = i > words ? b->w[i - words - 1] : 0;
		b->w[i] = bits ? hi << bits | lo >> (32 - bits) : hi;
	}
	b->n += words + 1;
	while (b->n > 0 && b->w[b->n - 1] == 0)
		b->n--;
}

/* a >= b 时减去b并返回1 */
static int big_try_sub(Big *a, Big *b)
{
	if (a->n < b->n)
		return 0;
	if (a->n == b->n) {
		int i = a->n - 1;
		while (i >= 0 && a->w[i] == b->w[i])
			i--;
		if (i >= 0 && a->w[i] < b->w[i])
			return 0;
	}
	long borrow = 0;
	for (int i = 0; i < a->n; i++) {
		borrow += (long)a->w[i] - (i < b->n ? (long)b->w[i] : 0);
		a->w[i] = (unsigned)borrow;
		borrow >>= 32;
	}
	while (a->n > 0 && a->w[a->n - 1] == 0)
		a->n--;
	return 1;
}

/* (m + 零头) * 2^e, m的最高位是1 -> double或float的二进制表示, 一半时取偶数 */
static unsigned long float_pack(unsigned long m, int e, int sticky, int single)
{
	int p = single ? 24 : 53, emin = single ? -126 : -1022, exp = e + 63;
	unsigned long inf = single ? 0x7f800000 : 0x7ff0000000000000;
	if (exp > 1 - emin)
		return inf;
	int drop = 64 - p + (exp < emin ? emin - exp : 0);   /* 非规格化数保留的位更少 */
	if (drop > 64)
		return 0;
	unsigned long q = drop == 64 ? 0 : m >> drop, rem = drop == 64 ? m : m & ((1ul << drop) - 1);
	unsigned long half = 1ul << (drop - 1);
	if (rem > half || (rem == half && (sticky || (q & 1))))
		q++;
	/* 进位会自然地进到指数里 */
	unsigned long b = exp < emin ? q : ((unsigned long)(exp - emin) << (p - 1)) + q;
	return b > inf ? inf : b;
}

/* 指数部分: 字母后面(可以有正负号)必须有数字, 否则它不属于这个数 */
static const char *parse_exp(const char *p, int letter, int *e)
{
	const char *q = p + 1;
	if (tolower(*p) != letter)
		return p;
	int minus = *q == '-', v = 0;
	if (*q == '+' || *q == '-')
		q++;
	if (!isdigit(*q))
		return p;
	for (; isdigit(*q); q++)
		if (v < 100000)
			v = v * 10 + *q - '0';
	*e += minus ? -v : v;
	return q;
}

static unsigned long hex_float_bits(const char *p, const char **end, int single)
{
	unsigned long m = 0;
	int e = 0, sticky = 0, point = 0;
	for (;; p++) {
		if (*p == '.' && !point) {
			point = 1;
			continue;
		}
		if (!isxdigit(*p))
			break;
		if (m >> 60) {           /* 位数已经足够 */
			sticky |= *p != '0';
			e += point ? 0 : 4;
		} else {
			m = m << 4 | digit_value(*p);
			e -= point ? 4 : 0;
		}
	}
	*end = parse_exp(p, 'p', &e);
	if (m == 0)
		return 0;
	for (; !(m >> 63); m <<= 1)
		e--;
	return float_pack(m, e, sticky, single);
}

/* 没有数字时*end等于p */
static unsigned long dec_float_bits(const char *p, const char **end, int single)
{
	Big n, m;
	n.n = 0;
	int nd = 0, e = 0, point = 0, any = 0, more = 0;   /* 值 = 前nd位数字组成的整数 * 10^e */
	const char *start = p;
	for (;; p++) {
		if (*p == '.' && !point) {
			point = 1;
			continue;
		}
		if (!isdigit(*p))
			break;
		any = 1;
		if (nd < BIG_DIGITS) {
			if (nd || *p != '0') {
				big_muladd(&n, 10, *p - '0');
				nd++;
			}
			e -= point;
		} else {
			more |= *p != '0';
			e += !point;
		}
	}
	*end = any ? parse_exp(p, 'e', &e) : start;
	if (nd == 0 || nd + e < -330)
		return 0;
	if (nd + e > 310)
		return single ? 0x7f800000 : 0x7ff0000000000000;

	/* 10^e = 5^e * 2^e: 5的幂乘到分子或分母上, 2的幂留到最后 */
	m.n = 1;
	m.w[0] = 1;
	for (int i = 0; i < (e < 0 ? -e : e); i++)
		big_muladd(e < 0 ? &m : &n, 5, 0);
	int s = 64 - (big_bits(&n) - big_bits(&m));        /* 使 n * 2^s / (m * 2^64) 在1/2和2之间 */
	big_shl(&m, s >= 0 ? 64 : 64 - s);
	if (s > 0)
		big_shl(&n, s);
	unsigned long q = 0;
	int steps = 0;
	for (; !(q >> 63); steps++) {
		q = q << 1 | big_try_sub(&n, &m);
		big_shl(&n, 1);
	}
	return float_pack(q, e - s + 65 - steps, n.n > 0 || more, single);
}

/* 不区分大小写, s是不是以小写的word开头 */
static int has_word(const char *s, const char *word)
{
	while (*word)
		if (tolower(*s++) != *word++)
			return 0;
	return 1;
}

/* 返回二进制表示, 不含符号 */
static unsigned long parse_float(const char *s, char **end, int single, int *neg)
{
	const char *p = s, *stop;
	unsigned long b;
	while (isspace(*p))
		p++;
	*neg = *p == '-';
	if (*p == '+' || *p == '-')
		p++;
	if (has_word(p, "inf")) {
		b = single ? 0x7f800000 : 0x7ff0000000000000;
		stop = p + (has_word(p, "infinity") ? 8 : 3);
	} else if (has_word(p, "nan")) {
		b = single ? 0x7fc00000 : 0x7ff8000000000000;
		stop = p + 3;
	} else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && (isxdigit(p[2]) || (p[2] == '.' && isxdigit(p[3])))) {
		b = hex_float_bits(p + 2, &stop, single);
	} else {
		b = dec_float_bits(p, &stop, single);
		if (stop == p)
			stop = s;
	}
	if (stop == s)
		*neg = 0;
	else if (b == (single ? 0x7f800000 : 0x7ff0000000000000) && tolower(*p) != 'i')
		errno = ERANGE;
	if (end)
		*end = (char *)stop;
	return b;
}

double strtod(const char *s, char **end)
{
	union { unsigned long b; double d; } u;
	int neg;
	u.b = parse_float(s, end, 0, &neg);
	u.b |= (unsigned long)neg << 63;
	return u.d;
}

float strtof(const char *s, char **end)   /* 不能先转成double: 会舍入两次 */
{
	union { unsigned b; float f; } u;
	int neg;
	u.b = (unsigned)parse_float(s, end, 1, &neg);
	u.b |= (unsigned)neg << 31;
	return u.f;
}

double atof(const char *s)
{
	return strtod(s, NULL);
}

/* math.h里的分类宏 (不需要-lm) */
int __fpclassify(double x)
{
	union { double d; unsigned long b; } u;
	u.d = x;
	unsigned long v = u.b << 1;
	if (v >= 0xffe0000000000000)
		return v == 0xffe0000000000000 ? FP_INFINITE : FP_NAN;
	return v == 0 ? FP_ZERO : v < (1ul << 53) ? FP_SUBNORMAL : FP_NORMAL;
}

int __fpclassifyf(float x)
{
	union { float f; unsigned b; } u;
	u.f = x;
	unsigned v = u.b << 1;
	if (v >= 0xff000000)
		return v == 0xff000000 ? FP_INFINITE : FP_NAN;
	return v == 0 ? FP_ZERO : v < (1u << 24) ? FP_SUBNORMAL : FP_NORMAL;
}

int __signbit(double x)
{
	union { double d; unsigned long b; } u;
	u.d = x;
	return (int)(u.b >> 63);
}

int atoi(const char *s)
{
	return (int)strtol(s, NULL, 10);
}

long atol(const char *s)
{
	return strtol(s, NULL, 10);
}

/* ================= 随机数、排序、查找 ================= */

static unsigned long rand_next = 1;

/* C标准里给出的示例实现 */
int rand(void)
{
	rand_next = rand_next * 1103515245 + 12345;
	return (int)((rand_next / 65536) % 32768);
}

void srand(unsigned int seed)
{
	rand_next = seed;
}

static void swap_bytes(char *a, char *b, size_t size)
{
	while (size--) {
		char t = *a;
		*a++ = *b;
		*b++ = t;
	}
}

/* 快速排序: 取中间元素为基准; 小区间用插入排序 */
void qsort(void *base, size_t n, size_t size, int (*compar)(const void *, const void *))
{
	char *a = base;
	while (n > 8) {
		swap_bytes(a, a + (n / 2) * size, size);   /* 基准放到最前 */
		size_t last = 0;
		for (size_t i = 1; i < n; i++)
			if (compar(a + i * size, a) < 0)
				swap_bytes(a + (++last) * size, a + i * size, size);
		swap_bytes(a, a + last * size, size);
		/* 先递归处理较小的一边, 较大的一边循环处理, 递归深度是O(log n) */
		if (last < n - last - 1) {
			qsort(a, last, size, compar);
			a += (last + 1) * size;
			n -= last + 1;
		} else {
			qsort(a + (last + 1) * size, n - last - 1, size, compar);
			n = last;
		}
	}
	for (size_t i = 1; i < n; i++)
		for (size_t j = i; j > 0 && compar(a + (j - 1) * size, a + j * size) > 0; j--)
			swap_bytes(a + (j - 1) * size, a + j * size, size);
}

void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*compar)(const void *, const void *))
{
	const char *a = base;
	size_t lo = 0, hi = n;
	while (lo < hi) {
		size_t mid = (lo + hi) / 2;
		int c = compar(key, a + mid * size);
		if (c == 0)
			return (void *)(a + mid * size);
		if (c < 0)
			hi = mid;
		else
			lo = mid + 1;
	}
	return NULL;
}

char *getenv(const char *name)
{
	(void)name;
	return NULL;   /* Astra没有环境变量 */
}

/* ================= 标准输入输出 ================= */

#define F_READ  1
#define F_WRITE 2
#define F_EOF   4
#define F_ERR   8
#define F_LINE  16    /* 行缓冲: 遇到换行就输出 */
#define F_NOBUF 32    /* 不缓冲 */

struct __FILE {
	int fd;
	int flags;
	char *buf;
	int cap;
	int len;          /* 写: 缓冲区里待输出的字节数; 读: 缓冲区里的有效字节数 */
	int pos;          /* 读: 下一个要读的位置 */
	int ungot;        /* ungetc放回的字符, -1表示没有 */
	FILE *next;       /* 所有打开的文件串成链表, exit时统一刷新 */
};

static char stdin_buf[BUFSIZ];
static char stdout_buf[BUFSIZ];
static FILE stdin_file = {0, F_READ, stdin_buf, BUFSIZ, 0, 0, -1, NULL};
static FILE stdout_file = {1, F_WRITE | F_LINE, stdout_buf, BUFSIZ, 0, 0, -1, NULL};
static FILE stderr_file = {2, F_WRITE | F_NOBUF, NULL, 0, 0, 0, -1, NULL};
FILE *stdin = &stdin_file;
FILE *stdout = &stdout_file;
FILE *stderr = &stderr_file;
static FILE *open_files;

static int flush_file(FILE *fp)
{
	if (!(fp->flags & F_WRITE) || fp->len == 0)
		return 0;
	int done = 0;
	while (done < fp->len) {
		int n = (int)write(fp->fd, fp->buf + done, fp->len - done);
		if (n <= 0) {
			fp->flags |= F_ERR;
			fp->len = 0;
			return EOF;
		}
		done += n;
	}
	fp->len = 0;
	return 0;
}

int fflush(FILE *fp)
{
	if (fp)
		return flush_file(fp);
	flush_file(stdout);
	flush_file(stderr);
	for (FILE *f = open_files; f; f = f->next)
		flush_file(f);
	return 0;
}

int fputc(int c, FILE *fp)
{
	if (!(fp->flags & F_WRITE))
		return EOF;
	char ch = (char)c;
	if (fp->flags & F_NOBUF) {
		if (write(fp->fd, &ch, 1) != 1) {
			fp->flags |= F_ERR;
			return EOF;
		}
		return (unsigned char)ch;
	}
	if (fp->len == fp->cap && flush_file(fp) == EOF)
		return EOF;
	fp->buf[fp->len++] = ch;
	if ((fp->flags & F_LINE) && ch == '\n')
		flush_file(fp);
	return (unsigned char)ch;
}

int putc(int c, FILE *fp)
{
	return fputc(c, fp);
}

int putchar(int c)
{
	return fputc(c, stdout);
}

int fputs(const char *s, FILE *fp)
{
	/* 不缓冲的文件一次写出整个字符串, 避免逐字节的系统调用 */
	if (fp->flags & F_NOBUF) {
		size_t n = strlen(s);
		return write(fp->fd, s, n) == (ssize_t)n ? 0 : EOF;
	}
	while (*s)
		if (fputc(*s++, fp) == EOF)
			return EOF;
	return 0;
}

int puts(const char *s)
{
	if (fputs(s, stdout) == EOF)
		return EOF;
	return fputc('\n', stdout) == EOF ? EOF : 0;
}

int fgetc(FILE *fp)
{
	if (fp->ungot >= 0) {
		int c = fp->ungot;
		fp->ungot = -1;
		return c;
	}
	if (!(fp->flags & F_READ))
		return EOF;
	if (fp->pos >= fp->len) {
		/* 从标准输入读之前先把提示信息输出 */
		if (fp == stdin)
			flush_file(stdout);
		int n = (int)read(fp->fd, fp->buf, fp->cap);
		if (n <= 0) {
			fp->flags |= n == 0 ? F_EOF : F_ERR;
			return EOF;
		}
		fp->len = n;
		fp->pos = 0;
	}
	return (unsigned char)fp->buf[fp->pos++];
}

int getc(FILE *fp)
{
	return fgetc(fp);
}

int getchar(void)
{
	return fgetc(stdin);
}

int ungetc(int c, FILE *fp)
{
	if (c == EOF)
		return EOF;
	fp->ungot = (unsigned char)c;
	fp->flags &= ~F_EOF;
	return c;
}

char *fgets(char *buf, int size, FILE *fp)
{
	int i = 0;
	while (i < size - 1) {
		int c = fgetc(fp);
		if (c == EOF)
			break;
		buf[i++] = (char)c;
		if (c == '\n')
			break;
	}
	if (i == 0)
		return NULL;
	buf[i] = 0;
	return buf;
}

int feof(FILE *fp)
{
	return (fp->flags & F_EOF) != 0;
}

int ferror(FILE *fp)
{
	return (fp->flags & F_ERR) != 0;
}

int fileno(FILE *fp)
{
	return fp->fd;
}

/* mode: "r" "w" "a" 以及带 "+" 的形式 ("b"被忽略) */
FILE *fopen(const char *path, const char *mode)
{
	int flags;
	int fl;
	if (mode[0] == 'r') {
		flags = strchr(mode, '+') ? O_RDWR : O_RDONLY;
		fl = F_READ | (strchr(mode, '+') ? F_WRITE : 0);
	} else if (mode[0] == 'w') {
		flags = (strchr(mode, '+') ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
		fl = F_WRITE | (strchr(mode, '+') ? F_READ : 0);
	} else if (mode[0] == 'a') {
		flags = (strchr(mode, '+') ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
		fl = F_WRITE | (strchr(mode, '+') ? F_READ : 0);
	} else {
		errno = EINVAL;
		return NULL;
	}
	int fd = open(path, flags);
	if (fd < 0)
		return NULL;
	FILE *fp = calloc(1, sizeof(FILE));
	char *buf = malloc(BUFSIZ);
	if (!fp || !buf) {
		close(fd);
		return NULL;
	}
	fp->fd = fd;
	fp->flags = fl;
	fp->buf = buf;
	fp->cap = BUFSIZ;
	fp->ungot = -1;
	fp->next = open_files;
	open_files = fp;
	return fp;
}

int fclose(FILE *fp)
{
	int r = flush_file(fp);
	close(fp->fd);
	if (fp == stdin || fp == stdout || fp == stderr)
		return r;
	for (FILE **pp = &open_files; *pp; pp = &(*pp)->next) {
		if (*pp == fp) {
			*pp = fp->next;
			break;
		}
	}
	free(fp->buf);
	free(fp);
	return r;
}

size_t fread(void *buf, size_t size, size_t n, FILE *fp)
{
	char *p = buf;
	size_t total = size * n, got = 0;
	while (got < total) {
		int c = fgetc(fp);
		if (c == EOF)
			break;
		p[got++] = (char)c;
	}
	return size ? got / size : 0;
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *fp)
{
	const char *p = buf;
	size_t total = size * n, done = 0;
	if (fp->flags & F_NOBUF) { /* 不缓冲: 整块写出, 不要逐字节 */
		while (done < total) {
			ssize_t w = write(fp->fd, p + done, total - done);
			if (w <= 0) {
				fp->flags |= F_ERR;
				break;
			}
			done += w;
		}
		return size ? done / size : 0;
	}
	while (done < total && fputc(p[done], fp) != EOF)
		done++;
	return size ? done / size : 0;
}

int fseek(FILE *fp, long offset, int whence)
{
	flush_file(fp);
	if (whence == SEEK_CUR)
		offset -= fp->len - fp->pos;   /* 读缓冲区里还没被取走的部分 */
	fp->len = fp->pos = 0;
	fp->ungot = -1;
	fp->flags &= ~F_EOF;
	return lseek(fp->fd, offset, whence) < 0 ? -1 : 0;
}

long ftell(FILE *fp)
{
	long pos = lseek(fp->fd, 0, SEEK_CUR);
	if (pos < 0)
		return -1;
	if (fp->flags & F_WRITE)
		return pos + fp->len;
	return pos - (fp->len - fp->pos);
}

void rewind(FILE *fp)
{
	fseek(fp, 0, SEEK_SET);
}

int remove(const char *path)
{
	return unlink(path);
}

int rename(const char *oldpath, const char *newpath)
{
	/* 内核完成整个改名; 这里只为了给出和原来一样的errno */
	struct stat from;
	if (stat(oldpath, &from) < 0)
		return -1;
	if (S_ISDIR(from.st_mode)) {
		errno = EPERM;
		return -1;
	}
	return sys_ret(__syscall(SYS_rename, oldpath, newpath), EINVAL);
}

void perror(const char *msg)
{
	if (msg && *msg)
		fprintf(stderr, "%s: %s\n", msg, strerror(errno));
	else
		fprintf(stderr, "%s\n", strerror(errno));
}

/* ---------------- printf ---------------- */

/* 输出的去处: FILE 或者 字符串缓冲区 (都为NULL时只计数) */
typedef struct {
	FILE *fp;
	char *buf;
	size_t size;     /* 缓冲区大小 (含结尾的'\0') */
	size_t n;        /* 已经"输出"的字符数 (可能超过缓冲区, snprintf要返回它) */
} Out;

static void out_char(Out *o, int c)
{
	if (o->fp)
		fputc(c, o->fp);
	else if (o->n + 1 < o->size)
		o->buf[o->n] = (char)c;
	o->n++;
}

static void out_pad(Out *o, int c, int n)
{
	while (n-- > 0)
		out_char(o, c);
}

/* ---------------- 浮点数的输出 ---------------- */

/* 一个浮点数的十进制展开: 0.d[0]d[1]d[2]... * 10^point */
typedef struct {
	int n;
	int point;
	char d[800];     /* double最多有767位有效数字 */
} Dec;

/*
	v = m * 2^e 的准确的十进制展开 (v > 0)
	e >= 0 时是整数 m*2^e; e < 0 时 m*2^e = m*5^-e / 10^-e, 所以算出整数 m*5^-e 再移动小数点。
	大整数以10^9为基数保存 (低位在前), 这样换成十进制数字时不需要做大整数除法
*/
static void dec_expand(Dec *x, double v)
{
	union { double d; unsigned long b; } u;
	u.d = v;
	unsigned long m = u.b & 0xfffffffffffff;
	int e = (int)(u.b >> 52 & 0x7ff);
	if (e)
		m |= 1ul << 52;
	else
		e = 1;
	e -= 1075;
	while (!(m & 1)) {           /* 去掉末尾的0, 通常能大大减少乘法的次数 */
		m >>= 1;
		e++;
	}
	unsigned w[90];
	int n = 0;
	for (; m; m /= 1000000000)
		w[n++] = (unsigned)(m % 1000000000);
	int left = e < 0 ? -e : e;
	while (left > 0) {
		int step = e < 0 ? (left < 13 ? left : 13) : (left < 29 ? left : 29);
		unsigned long mul = 1, carry = 0;
		if (e < 0)
			for (int i = 0; i < step; i++)
				mul *= 5;
		else
			mul <<= step;
		for (int i = 0; i < n; i++) {
			carry += w[i] * mul;
			w[i] = (unsigned)(carry % 1000000000);
			carry /= 1000000000;
		}
		for (; carry; carry /= 1000000000)
			w[n++] = (unsigned)(carry % 1000000000);
		left -= step;
	}
	x->n = 0;
	for (int i = n - 1; i >= 0; i--) {
		unsigned p = 100000000;
		for (int k = 0; k < 9; k++) {
			int digit = (int)(w[i] / p % 10);
			if (x->n || digit)
				x->d[x->n++] = (char)('0' + digit);
			p /= 10;
		}
	}
	x->point = x->n + (e < 0 ? e : 0);
	while (x->d[x->n - 1] == '0')   /* 末位非0, 舍入时只要看后面还有没有数字 */
		x->n--;
}

/* 只保留前keep位, 按"一半时取偶数"舍入 */
static void dec_round(Dec *x, int keep)
{
	if (keep >= x->n)
		return;
	if (keep < 0) {
		x->n = 0;
		return;
	}
	int up = x->d[keep] > '5';
	if (x->d[keep] == '5')
		up = keep + 1 < x->n || (keep > 0 && (x->d[keep - 1] & 1));   /* 后面还有数字就超过一半 */
	x->n = keep;
	if (!up)
		return;
	while (x->n > 0 && x->d[x->n - 1] == '9')
		x->n--;
	if (x->n > 0) {
		x->d[x->n - 1]++;
	} else {                     /* 99..9 -> 100..0 */
		x->d[0] = '1';
		x->n = 1;
		x->point++;
	}
}

static void out_digit(Out *o, Dec *x, int i)
{
	out_char(o, i >= 0 && i < x->n ? x->d[i] : '0');
}

static void out_exp(Out *o, int letter, int e, int min_digits)
{
	out_char(o, letter);
	out_char(o, e < 0 ? '-' : '+');
	if (e < 0)
		e = -e;
	char tmp[8];
	int n = 0;
	while (e || n < min_digits) {
		tmp[n++] = (char)('0' + e % 10);
		e /= 10;
	}
	while (n)
		out_char(o, tmp[--n]);
}

/* 输出已经舍入好的数。type: 'f' 或 'e', 小数点后prec位 */
static void out_dec(Out *o, Dec *x, int type, int letter, int prec, int alt)
{
	int first = 0;               /* 整数部分最后一位的下标 + 1 */
	if (type == 'e') {
		out_digit(o, x, 0);
		first = 1;
	} else {
		first = x->point;
		if (first <= 0)
			out_char(o, '0');
		for (int i = 0; i < first; i++)
			out_digit(o, x, i);
	}
	if (prec > 0 || alt)
		out_char(o, '.');
	for (int i = 0; i < prec; i++)
		out_digit(o, x, first + i);
	if (type == 'e')
		out_exp(o, letter, x->n ? x->point - 1 : 0, 2);
}

/* %a: 十六进制, 准确地写出二进制表示 0x1.8p+3 */
static void out_hex_float(Out *o, double v, int upper, int prec, int alt)
{
	union { double d; unsigned long b; } u;
	u.d = v;
	unsigned long m = u.b & 0xfffffffffffff;
	int e = (int)(u.b >> 52 & 0x7ff), digits = 13;
	if (e)
		m |= 1ul << 52;
	else
		e = v == 0 ? 1023 : 1;
	if (prec >= 0 && prec < 13) {
		int drop = 4 * (13 - prec);
		unsigned long rem = m & ((1ul << drop) - 1), half = 1ul << (drop - 1);
		m >>= drop;
		if (rem > half || (rem == half && (m & 1)))
			m++;
		m <<= drop;
		digits = prec;
	} else if (prec < 0) {
		while (digits > 0 && !(m >> 4 * (13 - digits) & 15))
			digits--;
	}
	const char *hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	out_char(o, (int)('0' + (m >> 52)));
	if (digits > 0 || prec > 0 || alt)
		out_char(o, '.');
	for (int i = 0; i < digits; i++)
		out_char(o, hex[m >> (48 - 4 * i) & 15]);
	if (prec > 13)
		out_pad(o, '0', prec - 13);
	out_exp(o, upper ? 'P' : 'p', e - 1023, 1);
}

typedef struct { int left, plus, space, alt, zero, width, prec; } Flags;

static void print_float(Out *o, double v, int conv, Flags *f)
{
	int upper = conv >= 'A' && conv <= 'Z', type = upper ? conv + 32 : conv;
	int prec = f->prec, alt = f->alt, neg = signbit(v) != 0;
	char sign = neg ? '-' : f->plus ? '+' : f->space ? ' ' : 0;
	const char *word = v != v ? (upper ? "NAN" : "nan") : isinf(v) ? (upper ? "INF" : "inf") : NULL;
	if (neg)
		v = -v;
	Dec x;
	x.n = 0;
	x.point = 1;
	if (!word && type != 'a') {
		if (v != 0)
			dec_expand(&x, v);
		if (prec < 0)
			prec = 6;
		if (type == 'g') {
			/* 有效数字最多prec位; 指数在[-4, prec)里时用f的写法, 并去掉末尾的0 */
			if (prec == 0)
				prec = 1;
			dec_round(&x, prec);
			int e = x.n ? x.point - 1 : 0;
			if (!alt)
				while (x.n > 0 && x.d[x.n - 1] == '0')
					x.n--;
			type = e < -4 || e >= prec ? 'e' : 'f';
			int shown = alt ? prec : x.n ? x.n : 1;
			prec = type == 'e' ? shown - 1 : shown - 1 - e;
			if (prec < 0)
				prec = 0;
		} else {
			dec_round(&x, type == 'e' ? prec + 1 : prec + x.point);
		}
	}

	/* 先只计数得到长度, 补齐之后再真正输出 */
	Out count = {NULL, NULL, 0, 0};
	int pad = 0;
	for (int pass = 0; pass < 2; pass++) {
		Out *to = pass ? o : &count;
		if (pass) {
			int total = (int)count.n + (sign != 0) + (conv == 'a' || conv == 'A' ? (word ? 0 : 2) : 0);
			pad = f->width > total ? f->width - total : 0;
			int zeros = f->zero && !f->left && !word;
			if (!f->left && !zeros)
				out_pad(o, ' ', pad);
			if (sign)
				out_char(o, sign);
			if (!word && type == 'a') {
				out_char(o, '0');
				out_char(o, upper ? 'X' : 'x');
			}
			if (zeros)
				out_pad(o, '0', pad);
		}
		if (word)
			for (int i = 0; i < 3; i++)
				out_char(to, word[i]);
		else if (type == 'a')
			out_hex_float(to, v, upper, prec, alt);
		else
			out_dec(to, &x, type, upper ? 'E' : 'e', prec, alt);
	}
	if (f->left)
		out_pad(o, ' ', pad);
}

/*
	格式说明: %[标志][宽度][.精度][长度]转换
	标志 - + 空格 # 0; 长度 hh h l ll z t; 转换 d i u x X o c s p % 以及浮点的 f e g a (和大写)
*/
static int do_printf(Out *o, const char *fmt, va_list ap)
{
	for (const char *p = fmt; *p; p++) {
		if (*p != '%') {
			out_char(o, *p);
			continue;
		}
		p++;
		int left = 0, plus = 0, space = 0, alt = 0, zero = 0;
		for (;; p++) {
			if (*p == '-') left = 1;
			else if (*p == '+') plus = 1;
			else if (*p == ' ') space = 1;
			else if (*p == '#') alt = 1;
			else if (*p == '0') zero = 1;
			else break;
		}
		int width = 0;
		if (*p == '*') {
			width = va_arg(ap, int);
			if (width < 0) {
				left = 1;
				width = -width;
			}
			p++;
		} else {
			while (isdigit(*p))
				width = width * 10 + (*p++ - '0');
		}
		int prec = -1;
		if (*p == '.') {
			p++;
			prec = 0;
			if (*p == '*') {
				prec = va_arg(ap, int);
				p++;
			} else {
				while (isdigit(*p))
					prec = prec * 10 + (*p++ - '0');
			}
		}
		int lng = 0;   /* 0: int, 1: long, -1: short, -2: char */
		for (;; p++) {
			if (*p == 'l' || *p == 'z' || *p == 't' || *p == 'j') lng = 1;
			else if (*p == 'h') lng = lng < 0 ? -2 : -1;
			else break;
		}

		char tmp[32];
		const char *s = tmp;
		int len = 0;
		char sign = 0;
		const char *prefix = "";
		switch (*p) {
		case 'd':
		case 'i': {
			long v = lng == 1 ? va_arg(ap, long) : va_arg(ap, int);
			if (lng == -1) v = (short)v;
			if (lng == -2) v = (signed char)v;
			unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;
			if (v < 0) sign = '-';
			else if (plus) sign = '+';
			else if (space) sign = ' ';
			char rev[24];
			int k = 0;
			do {
				rev[k++] = (char)('0' + u % 10);
				u /= 10;
			} while (u);
			while (k)
				tmp[len++] = rev[--k];
			if (prec == 0 && v == 0)
				len = 0;
			break;
		}
		case 'u':
		case 'x':
		case 'X':
		case 'o':
		case 'p': {
			unsigned long u;
			int base = *p == 'o' ? 8 : *p == 'u' ? 10 : 16;
			if (*p == 'p') {
				u = (unsigned long)va_arg(ap, void *);
				prefix = "0x";
			} else {
				u = lng == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
				if (lng == -1) u = (unsigned short)u;
				if (lng == -2) u = (unsigned char)u;
				if (alt && u && base == 16) prefix = *p == 'X' ? "0X" : "0x";
				if (alt && base == 8) prefix = "0";
			}
			const char *digits = *p == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
			char rev[24];
			int k = 0;
			do {
				rev[k++] = digits[u % base];
				u /= base;
			} while (u);
			while (k)
				tmp[len++] = rev[--k];
			break;
		}
		case 'c':
			tmp[len++] = (char)va_arg(ap, int);
			break;
		case 's':
			s = va_arg(ap, const char *);
			if (!s)
				s = "(null)";
			len = (int)strlen(s);
			if (prec >= 0 && prec < len)
				len = prec;
			prec = -1;
			break;
		case 'f':
		case 'F':
		case 'e':
		case 'E':
		case 'g':
		case 'G':
		case 'a':
		case 'A': {
			Flags f = {left, plus, space, alt, zero, width, prec};
			print_float(o, va_arg(ap, double), *p, &f);
			continue;
		}
		case '%':
			tmp[len++] = '%';
			break;
		case 0:
			return (int)o->n;
		default:
			tmp[len++] = '%';
			tmp[len++] = *p;
			break;
		}
		/* 精度: 数字至少输出这么多位 */
		int zeros = (prec > len && *p != 's' && *p != 'c') ? prec - len : 0;
		int total = len + zeros + (sign != 0) + (int)strlen(prefix);
		int pad = width > total ? width - total : 0;
		if (zero && !left && prec < 0) {
			zeros += pad;
			pad = 0;
		}
		if (!left)
			out_pad(o, ' ', pad);
		if (sign)
			out_char(o, sign);
		for (const char *q = prefix; *q; q++)
			out_char(o, *q);
		out_pad(o, '0', zeros);
		for (int i = 0; i < len; i++)
			out_char(o, s[i]);
		if (left)
			out_pad(o, ' ', pad);
	}
	return (int)o->n;
}

int vfprintf(FILE *fp, const char *fmt, va_list ap)
{
	if (!(fp->flags & F_NOBUF) || !(fp->flags & F_WRITE)) {
		Out o = {fp, NULL, 0, 0};
		return do_printf(&o, fmt, ap);
	}
	/*
		不缓冲的文件(stderr): 借一个栈上的缓冲区, 一次调用只write一次, 而不是一个字符一次
		(超过缓冲区大小的输出仍会分成几次)
	*/
	char tmp[1024];
	FILE t = *fp;
	t.flags &= ~F_NOBUF;
	t.buf = tmp;
	t.cap = sizeof(tmp);
	t.len = 0;
	Out o = {&t, NULL, 0, 0};
	int n = do_printf(&o, fmt, ap);
	flush_file(&t);
	fp->flags |= t.flags & F_ERR;
	return n;
}

int vprintf(const char *fmt, va_list ap)
{
	return vfprintf(stdout, fmt, ap);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
	Out o = {NULL, buf, size, 0};
	int n = do_printf(&o, fmt, ap);
	if (size)
		buf[o.n < size ? o.n : size - 1] = 0;
	return n;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
	return vsnprintf(buf, (size_t)INT_MAX, fmt, ap);
}

int printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vfprintf(stdout, fmt, ap);
	va_end(ap);
	return n;
}

int fprintf(FILE *fp, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vfprintf(fp, fmt, ap);
	va_end(ap);
	return n;
}

int sprintf(char *buf, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsprintf(buf, fmt, ap);
	va_end(ap);
	return n;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	return n;
}

/* ---------------- scanf ---------------- */

/* 输入的来源: FILE 或 字符串 */
typedef struct {
	FILE *fp;
	const char *str;
	int count;       /* 已经读取的字符数 (%n) */
} In;

static int in_get(In *in)
{
	int c;
	if (in->fp)
		c = fgetc(in->fp);
	else
		c = *in->str ? (unsigned char)*in->str++ : EOF;
	if (c != EOF)
		in->count++;
	return c;
}

static void in_unget(In *in, int c)
{
	if (c == EOF)
		return;
	in->count--;
	if (in->fp)
		ungetc(c, in->fp);
	else
		in->str--;
}

/*
	读一个浮点数的文字: 只能退回一个字符, 所以边读边检查是否还可能构成一个数。
	"1ex" 这样的输入读到x才知道e不属于这个数, 这时e已经读走了, 得到的值是1 (与glibc相同)
*/
static int scan_float_text(In *in, int c, int width, char *buf, int size)
{
	int n = 0, digits = 0, point = 0, exp = 0, hex = 0, word = 0;
	while (c != EOF && n < width && n < size - 1) {
		int lower = tolower(c), prev = n ? tolower(buf[n - 1]) : 0;
		if (c == '+' || c == '-') {
			if (n && !(exp && (prev == 'e' || prev == 'p')))
				break;
		} else if (word || (!digits && !point && !hex && isalpha(c))) {   /* inf infinity nan */
			const char *full = word ? (word == 'i' ? "infinity" : "nan") : NULL;
			if (!word && lower != 'i' && lower != 'n')
				break;
			if (word && full[digits] != lower)
				break;
			if (!word)
				word = lower;
			digits++;
		} else if (c == '.') {
			if (point || exp)
				break;
			point = 1;
		} else if (isdigit(c) || (hex && !exp && isxdigit(c))) {
			digits++;
		} else if (lower == 'x' && digits == 1 && prev == '0' && !point && !hex) {
			hex = 1;
			digits = 0;
		} else if (lower == (hex ? 'p' : 'e') && digits && !exp) {
			exp = 1;
		} else {
			break;
		}
		buf[n++] = (char)c;
		c = in_get(in);
	}
	in_unget(in, c);
	buf[n] = 0;
	return n;
}

/* 支持 %d %i %u %x %o %f %e %g %a %c %s %n %% 以及 l/h 长度修饰和宽度, 返回成功赋值的个数 */
static int do_scanf(In *in, const char *fmt, va_list ap)
{
	int assigned = 0;
	for (const char *p = fmt; *p; p++) {
		if (isspace(*p)) {
			int c;
			while (isspace(c = in_get(in)))
				;
			in_unget(in, c);
			continue;
		}
		if (*p != '%') {
			int c = in_get(in);
			if (c != *p) {
				in_unget(in, c);
				return assigned;
			}
			continue;
		}
		p++;
		int skip_assign = 0;
		if (*p == '*') {
			skip_assign = 1;
			p++;
		}
		int width = 0;
		while (isdigit(*p))
			width = width * 10 + (*p++ - '0');
		int lng = 0;
		for (;; p++) {
			if (*p == 'l' || *p == 'z') lng = 1;
			else if (*p == 'h') lng = lng < 0 ? -2 : -1;
			else break;
		}
		if (*p == '%') {
			int c;
			while (isspace(c = in_get(in)))
				;
			if (c != '%') {
				in_unget(in, c);
				return assigned;
			}
			continue;
		}
		if (*p == 'n') {
			if (!skip_assign)
				*va_arg(ap, int *) = in->count;
			continue;
		}
		if (*p == 'c') {
			if (width == 0)
				width = 1;
			char *dst = skip_assign ? NULL : va_arg(ap, char *);
			for (int i = 0; i < width; i++) {
				int c = in_get(in);
				if (c == EOF)
					return assigned ? assigned : EOF;
				if (dst)
					dst[i] = (char)c;
			}
			if (dst)
				assigned++;
			continue;
		}
		/* 其余转换先跳过空白 */
		int c;
		while (isspace(c = in_get(in)))
			;
		if (c == EOF)
			return assigned ? assigned : EOF;
		if (width == 0)
			width = INT_MAX;
		if (*p == 's') {
			char *dst = skip_assign ? NULL : va_arg(ap, char *);
			int i = 0;
			while (c != EOF && !isspace(c) && i < width) {
				if (dst)
					dst[i] = (char)c;
				i++;
				c = in_get(in);
			}
			in_unget(in, c);
			if (dst) {
				dst[i] = 0;
				assigned++;
			}
			continue;
		}
		int low = tolower(*p);
		if (low == 'f' || low == 'e' || low == 'g' || low == 'a') {
			char text[1024], *stop;
			scan_float_text(in, c, width, text, sizeof(text));
			double d = lng == 1 ? strtod(text, &stop) : strtof(text, &stop);
			if (stop == text || (*stop && toupper(*stop) != 'E' && toupper(*stop) != 'P'))
				return assigned;
			if (skip_assign)
				continue;
			if (lng == 1)
				*va_arg(ap, double *) = d;
			else
				*va_arg(ap, float *) = (float)d;
			assigned++;
			continue;
		}
		int base = (*p == 'x' || *p == 'X') ? 16 : *p == 'o' ? 8 : (*p == 'i') ? 0 : 10;
		if (*p != 'd' && *p != 'i' && *p != 'u' && *p != 'x' && *p != 'X' && *p != 'o')
			return assigned;
		char num[64];
		int n = 0;
		while (c != EOF && n < 63 && n < width) {
			int ok = isxdigit(c) || ((c == '-' || c == '+') && n == 0) || ((c == 'x' || c == 'X') && n > 0);
			if (!ok)
				break;
			if (base == 10 && !isdigit(c) && !(n == 0 && (c == '-' || c == '+')))
				break;
			num[n++] = (char)c;
			c = in_get(in);
		}
		in_unget(in, c);
		num[n] = 0;
		char *end;
		unsigned long v = strtoul(num, &end, base);
		if (end == num)
			return assigned;
		if (skip_assign)
			continue;
		if (lng == 1)
			*va_arg(ap, long *) = (long)v;
		else if (lng == -1)
			*va_arg(ap, short *) = (short)v;
		else if (lng == -2)
			*va_arg(ap, char *) = (char)v;
		else
			*va_arg(ap, int *) = (int)v;
		assigned++;
	}
	return assigned;
}

int fscanf(FILE *fp, const char *fmt, ...)
{
	In in = {fp, NULL, 0};
	va_list ap;
	va_start(ap, fmt);
	int n = do_scanf(&in, fmt, ap);
	va_end(ap);
	return n;
}

int scanf(const char *fmt, ...)
{
	In in = {stdin, NULL, 0};
	va_list ap;
	va_start(ap, fmt);
	int n = do_scanf(&in, fmt, ap);
	va_end(ap);
	return n;
}

int sscanf(const char *str, const char *fmt, ...)
{
	In in = {NULL, str, 0};
	va_list ap;
	va_start(ap, fmt);
	int n = do_scanf(&in, fmt, ap);
	va_end(ap);
	return n;
}

/* ================= 程序的开始与结束 ================= */

#define MAX_ATEXIT 32
static void (*atexit_fns[MAX_ATEXIT])(void);
static int n_atexit;

int atexit(void (*fn)(void))
{
	if (n_atexit == MAX_ATEXIT)
		return -1;
	atexit_fns[n_atexit++] = fn;
	return 0;
}

void exit(int status)
{
	while (n_atexit > 0)
		atexit_fns[--n_atexit]();
	fflush(NULL);
	_exit(status);
}

void abort(void)
{
	fflush(NULL);
	raise(SIGKILL);
	_exit(134);
}

void __assert_fail(const char *expr, const char *file, int line, const char *func)
{
	fprintf(stderr, "%s:%d: %s: Assertion `%s' failed.\n", file, line, func, expr);
	abort();
}

int main(int argc, char **argv);

/* crt0.s 的 _start 调用这里: a0 = argc, a1 = argv */
void __libc_start_main(int argc, char **argv)
{
	exit(main(argc, argv));
}
