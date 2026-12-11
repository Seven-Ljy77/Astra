/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab2 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 从begin开始对连续n个字节赋值c
// 物理页分配(清零4KB)是热点路径, 所以对齐部分按8字节一次写入
// 签名与标准C一致: Rust编译出的代码(以及gcc的隐式调用)会按标准ABI调用memset/memmove
void *memset(void *begin, int c, unsigned long n)
{
    uint8 data = (uint8)c;
    uint8 *list = (uint8 *)begin;

    // 先处理到8字节对齐之前的部分
    while (n > 0 && ((uint64)list & 7) != 0)
    {
        *list++ = data;
        n--;
    }

    // 对齐部分: 每次写8个字节
    uint64 word = 0x0101010101010101ul * data;
    while (n >= 8)
    {
        *(uint64 *)list = word;
        list += 8;
        n -= 8;
    }

    // 剩余的尾巴
    while (n > 0)
    {
        *list++ = data;
        n--;
    }
    return begin;
}

// 从src向dst拷贝n个字节的数据
// 允许两段内存重叠: dst落在src后面时必须从后往前拷, 否则会覆盖还没拷贝的数据
void *memmove(void *dst, const void *src, unsigned long n)
{
    char *d = dst;
    const char *s = src;
    if (d < s || d >= s + n)
    {
        // 两个地址同样8字节对齐时(例如整页拷贝), 先按字节拷到对齐, 再每次拷8个字节
        if ((((uint64)d ^ (uint64)s) & 7) == 0)
        {
            while (n > 0 && ((uint64)d & 7) != 0)
            {
                *d++ = *s++;
                n--;
            }
            while (n >= 8)
            {
                *(uint64 *)d = *(const uint64 *)s;
                d += 8;
                s += 8;
                n -= 8;
            }
        }
        while (n--)
            *d++ = *s++;
    }
    else
    {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}

// 编译器在处理结构体赋值时会隐式调用memcpy, 因此内核必须自己提供它
void *memcpy(void *dst, const void *src, unsigned long n)
{
    memmove(dst, src, (uint32)n);
    return dst;
}

// 字符串p的前n个字符与q做比较
// 按照ASCII码大小逐个比较
// 相同返回0 大于或小于返回正数或负数
int strncmp(const char *p, const char *q, uint32 n)
{
    while (n > 0 && *p && *p == *q)
        n--, p++, q++;
    if (n == 0)
        return 0;
    return (uint8)*p - (uint8)*q;
}

// 返回字符串长度
int strlen(const char *str)
{
  int i = 0;
  for (i = 0; str[i] != '\0'; i++)
    ;
  return i;
}