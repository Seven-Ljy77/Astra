/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "help.h"
#include <stdarg.h>

/* helper function */

void memset(void *begin, uint8 data, uint32 n)
{
    uint8 *list = (uint8 *)begin;
    for (uint32 i = 0; i < n; i++)
        list[i] = data;
}

void memmove(void *dst, const void *src, uint32 n)
{
    char *d = dst;
    const char *s = src;
    while (n--)
    {
        *d = *s;
        d++;
        s++;
    }
}

int strncmp(const char *p, const char *q, uint32 n)
{
    while (n > 0 && *p && *p == *q)
        n--, p++, q++;
    if (n == 0)
        return 0;
    return (uint8)*p - (uint8)*q;
}

int strcmp(const char *p, const char *q)
{
    while (*p && *p == *q)
        p++, q++;
    return (uint8)*p - (uint8)*q;
}

char *strcpy(char *dst, const char *src)
{
    char *d = dst;
    while ((*d++ = *src++) != '\0')
        ;
    return dst;
}

char *strchr(const char *s, char c)
{
    for (; *s; s++) {
        if (*s == c)
            return (char *)s;
    }
    return NULL;
}

int atoi(const char *s)
{
    int n = 0, neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    while (*s >= '0' && *s <= '9')
        n = n * 10 + (*s++ - '0');
    return neg ? -n : n;
}

/* 表格输出: 左对齐的字符串 */
void put_col(uint32 fd, const char *s, int width)
{
    char buf[128];
    int n = 0;
    for (; s[n] && n < (int)sizeof(buf) - 1; n++)
        buf[n] = s[n];
    while (n < width && n < (int)sizeof(buf) - 1)
        buf[n++] = ' ';
    sys_write(fd, n, buf);
}

/* 表格输出: 右对齐的整数 */
void put_num(uint32 fd, int n, int width)
{
    char digits[12], buf[64];
    int len = 0, neg = n < 0;
    unsigned int u = neg ? -(unsigned int)n : (unsigned int)n;
    do {
        digits[len++] = '0' + u % 10;
        u /= 10;
    } while (u > 0);
    if (neg)
        digits[len++] = '-';
    int k = 0;
    for (int i = len; i < width && k < (int)sizeof(buf) - 12; i++)
        buf[k++] = ' ';
    while (len > 0)
        buf[k++] = digits[--len];
    sys_write(fd, k, buf);
}

uint64 rdtime()
{
    uint64 t;
    asm volatile("rdtime %0" : "=r"(t));
    return t;
}

int strlen(const char *str)
{
  int i = 0;
  for (i = 0; str[i] != '\0'; i++)
    ;
  return i;
}

/* stdin stdout stderr */

uint32 stdin(char *str, uint32 len)
{
	return sys_read(STDIN, len, str);
}

uint32 stdout(char *str, uint32 len)
{
	return sys_write(STDOUT, len, str);
}

uint32 stderr(char *str, uint32 len)
{
	return sys_write(STDERR, len, str);
}

/* 格式化输出 fprintf */

/*
    fprintf一次调用只产生一次write: 先写入缓冲区, 满了或者结束时再flush。
    否则一条消息会被拆成很多次write, 写到stderr设备时每次都会带上"ERROR: "前缀,
    重定向到管道时也会和其他进程的输出交错得更碎。
*/
static char obuf[256];
static uint32 olen;

static void flush_out(uint32 fd)
{
    if (olen > 0)
        sys_write(fd, olen, obuf);
    olen = 0;
}

static void emit(uint32 fd, uint32 n, const char *p)
{
    for (uint32 i = 0; i < n; i++) {
        if (olen == sizeof(obuf))
            flush_out(fd);
        obuf[olen++] = p[i];
    }
}

static char digits[] = "0123456789ABCDEF";

static void printint(uint32 fd, int xx, int base, int sign)
{
    char buf[16 + 1];
    int i;
    uint32 x;

    if (sign && (sign = xx < 0))
        x = -xx;
    else
        x = xx;

    buf[16] = 0;
    i = 15;
    do
    {
        buf[i--] = digits[x % base];
    } while ((x /= base) != 0);

    if (sign)
        buf[i--] = '-';
    i++;
    if (i < 0)
        emit(fd, 14, "printint error");
    emit(fd, 16 - i, buf + i);
}

static void printptr(uint32 fd, uint64 x)
{
    int i = 0, j;
    char buf[32 + 1];
    buf[i++] = '0';
    buf[i++] = 'x';
    for (j = 0; j < (sizeof(uint64) * 2); j++, x <<= 4)
        buf[i++] = digits[x >> (sizeof(uint64) * 8 - 4)];
    buf[i] = 0;
    emit(fd, i, buf);
}

void fprintf(uint32 fd, const char *fmt, ...)
{
    va_list ap;
    int l = 0;
    char *a, *z, *s = (char *)fmt;
	char c;

    va_start(ap, fmt);
    for (;;)
    {
        if (!*s)
            break;
        for (a = s; *s && *s != '%'; s++)
            ;
        for (z = s; s[0] == '%' && s[1] == '%'; z++, s += 2)
            ;
        l = z - a;
        emit(fd, l, a);
        if (l)
            continue;
        if (s[1] == 0)
            break;
        switch (s[1])
        {
        case 'd':
            printint(fd, va_arg(ap, int), 10, 1);
            break;
        case 'x':
            printint(fd, va_arg(ap, int), 16, 1);
            break;
        case 'p':
            printptr(fd, va_arg(ap, uint64));
            break;
		case 'c':
			c = va_arg(ap, int);
			emit(fd, 1, &c);
			break;
        case 's':
            if ((a = va_arg(ap, char*)) == 0)
                a = "(null)";
            l = strlen(a);
            emit(fd, l, a);
            break;
        default:
            emit(fd, 1, "%");
            emit(fd, 1, s + 1);
            break;
        }
        s += 2;
    }
    va_end(ap);
    flush_out(fd);
}

/* 辅助输出dentry和fstat */

char *file_type[] = {"data", "dir", "device"};

void print_fstat(file_stat_t *stat, char *filename)
{
    fprintf(STDOUT, "file %s: type = %s, inum = %d, nlink = %d, size = %d, offset = %d\n",
        filename, file_type[stat->type], stat->inode_num, (uint32)(stat->nlink), stat->size, stat->offset);
}

void print_dentries(dentry_t* de, uint32 len, char *filename)
{
    fprintf(STDOUT, "directory %s:\n", filename);
    for (uint32 i = 0; i < len / sizeof(dentry_t); i++)
        fprintf(STDOUT, "dentry %d: inum = %d, name = %s\n", i, de[i].inode_num, de[i].name);
}