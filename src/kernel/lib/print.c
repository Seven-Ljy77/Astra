/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/* 标准输出和报错机制 */
#include <stdarg.h>
#include "mod.h"

static char digits[] = "0123456789abcdef";

/* printf的自旋锁 */
static spinlock_t print_lk;

/* 初始化uart + 初始化printf锁 */
void print_init(void)
{
    uart_init();
    cons_init();
    spinlock_init(&print_lk, "printf");
}

/* %d %p */
static void printint(int xx, int base, int sign)
{
    if (sign == 0) {
        uart_putc_sync('0');
        uart_putc_sync('x');
    }

    char buf[16];
    int i;
    uint32 x;

    if (sign && (sign = xx < 0))
        x = -xx;
    else
        x = xx;

    i = 0;
    do
    {
        buf[i++] = digits[x % base];
    } while ((x /= base) != 0);

    if (sign)
        buf[i++] = '-';

    while (--i >= 0)
        uart_putc_sync(buf[i]);
}

/* %x */
static void printptr(uint64 x)
{
    uart_putc_sync('0');
    uart_putc_sync('x');
    for (int i = 0; i < (sizeof(uint64) * 2); i++, x <<= 4)
        uart_putc_sync(digits[x >> (sizeof(uint64) * 8 - 4)]);
}

/*
    标准化输出, 需要支持:
    1. %d (32位有符号数,以10进制输出)
    2. %p (32位无符号数,以16进制输出)            输出包含 0x 不会补全前导零
    3. %x (64位无符号数,以0x开头的16进制输出)     输出包含 0x 会补全前导零
    4. %c (单个字符)
    5. %s (字符串)
    提示: stdarg.h中的va_list中包括你需要的参数地址
*/
void printf(const char *fmt, ...)
{
    spinlock_acquire(&print_lk);

    va_list ap;
    va_start(ap , fmt);

    int len = 0;
    while (fmt[len] != '\0') {
        if (fmt[len+1] == '\0') // 结尾
            uart_putc_sync(fmt[len]);
        else if (fmt[len] == '%' && fmt[len+1] == '%'){ // 双 %
            uart_putc_sync('%');
            len ++;
        }
        else if (fmt[len] != '%' || ( // 非 % 字符或 % 后接非规范字符
                fmt[len] == '%' && (
                    fmt[len+1] != 'd' && fmt[len+1] != 'p' && fmt[len+1] != 'x' && fmt[len+1] != 'c' && fmt[len+1] != 's'
                )
            )
        )
            uart_putc_sync(fmt[len]);
        else { // % 字符处理
            len++;
            switch (fmt[len])
            {
                case 'd':
                    printint(va_arg(ap , int32) , 10 , 1);
                    break;
                case 'p':
                    printint(va_arg(ap , uint32) , 16 , 0);
                    break;
                case 'x':
                    printptr(va_arg(ap , uint64));
                    break;
                case 'c':
                    uart_putc_sync(va_arg(ap , int));
                    break;
                case 's': {
                    char *str = va_arg(ap , char*);
                    if (str == NULL)
                        str = "(null)";
                    int l = 0;
                    while (str[l] != '\0'){
                        uart_putc_sync(str[l]);
                        l++;
                    }
                    break;
                }

                default:
                    break;
            }
        }

        len++;
    }

    va_end(ap);

    spinlock_release(&print_lk);
}



/* 如果发生panic, UART的停止标志 */
volatile int panicked = 0;

/* 报错并终止输出 */
void panic(const char *s)
{
    printf("panic! %s\n", s);
    panicked = 1;
    while (1)
        ;
}

/* 如果不满足条件, 则调用panic */
void assert(bool condition, const char *warning)
{
    if (!condition)
        panic(warning);
}
