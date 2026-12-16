/*
 * stdarg.h: 可变参数 (Astra libc)
 * Astra gcc: 可变参数函数在序言里把a0~a7存到帧指针下方, 与调用者压在栈上的参数连成一片,
 * 每个参数占8字节 (9~16字节的结构体占两份, 更大的结构体传来的是地址), va_list就是指向"下一个参数"的指针
 */
#ifndef _STDARG_H
#define _STDARG_H

#ifdef __ASTRA_GCC__
typedef char *va_list;
#define va_start(ap, last) ((ap) = __builtin_va_start())
#define __va_size(type)    ((long)(sizeof(type) + 7) / 8 * 8)
#define va_arg(ap, type)   (*(type *)(sizeof(type) > 16 ? *(char **)(((ap) += 8) - 8) : \
			      ((ap) += __va_size(type)) - __va_size(type)))
#define va_end(ap)         ((void)0)
#define va_copy(dst, src)  ((dst) = (src))
#else
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type)   __builtin_va_arg(ap, type)
#define va_end(ap)         __builtin_va_end(ap)
#define va_copy(dst, src)  __builtin_va_copy(dst, src)
#endif

#endif
