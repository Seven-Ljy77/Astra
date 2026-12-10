/* stddef.h: 基本类型与宏 (Astra libc) */
#ifndef _STDDEF_H
#define _STDDEF_H

typedef unsigned long size_t;
typedef long ptrdiff_t;
typedef long ssize_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

#ifdef __ASTRA_GCC__
#define offsetof(type, member) ((size_t)&((type *)0)->member)
#else
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif

#endif
