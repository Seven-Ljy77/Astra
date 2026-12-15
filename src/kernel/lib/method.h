/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once

/* print.c: 标准输出与错误处理函数 */

void print_init(void);
void printf(const char *fmt, ...);
void print_lock_for_test(void);

/* panic.c: 报错、调用栈、停下所有核 */

void panic(const char *s);
void assert(bool condition, const char *warning);
void panic_enter(void); // 停下其他核, 之后只有当前核能输出
void panic_check(void); // 别的核panic了就停下 (trap入口、自旋等锁、串口输出时调用)
bool panic_owner(void); // 当前核正在处理panic
int panic_test(int n);  // 触发一次panic (PANIC_TEST=1)

/* console.c: 控制台 (行缓冲的输入输出) */

void cons_init();
uint32 cons_write(uint32 len, uint64 src, bool is_user_src);
uint32 cons_read(uint32 len, uint64 dst, bool is_user_dst);
void cons_edit(int c);
void cons_set_raw(bool raw, int pid);
void cons_proc_exit(int pid);
uint32 cons_wait(uint32 ticks);
void cons_timer_tick(void);
void cons_set_fg(int pgid);

/* uart.c: UART驱动函数 */

void uart_init(void);
void uart_enable_rx_interrupt(void);
void uart_putc_sync(int c);
int uart_getc_sync(void);
void uart_intr(void);

/* cpu.c: 获得CPU信息 */

int mycpuid(void);
cpu_t *mycpu(void);
proc_t *myproc(void);

/* utils.c: 一些常用的工具函数 */

void *memset(void *begin, int c, unsigned long n);
void *memmove(void *dst, const void *src, unsigned long n);
void *memcpy(void *dst, const void *src, unsigned long n);
int strncmp(const char *p, const char *q, uint32 n);
int strlen(const char *str);
