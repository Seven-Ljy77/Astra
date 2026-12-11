/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once
#include "../arch/type.h"
#include "../proc/type.h"
#include <stdarg.h>

// the UART control registers.
// some have different meanings for
// read vs write.
// see http://byterunner.com/16550.html

#define RHR 0 // receive holding register (for input bytes)
#define THR 0 // transmit holding register (for output bytes)
#define IER 1 // interrupt enable register
#define IER_TX_ENABLE (1 << 1)
#define IER_RX_ENABLE (1 << 0)
#define FCR 2 // FIFO control register
#define FCR_FIFO_ENABLE (1 << 0)
#define FCR_FIFO_CLEAR (3 << 1) // clear the content of the two FIFOs
#define ISR 2                   // interrupt status register
#define LCR 3                   // line control register
#define LCR_EIGHT_BITS (3 << 0)
#define LCR_BAUD_LATCH (1 << 7) // special mode to set baud rate
#define LSR 5                   // line status register
#define LSR_RX_READY (1 << 0)   // input is waiting to be read from RHR
#define LSR_TX_IDLE (1 << 5)    // THR can accept another character to send

// 读写寄存器的宏定义
#ifdef VISIONFIVE2
#define Reg(reg) // TODO
#else
#define Reg(reg) ((volatile unsigned char *)(UART_BASE + (reg)))
#endif
#define ReadReg(reg) (*(Reg(reg)))
#define WriteReg(reg, v) (*(Reg(reg)) = (v))

// UART 相关
#define UART_BASE 0x10000000ul
#ifdef VISIONFIVE2
#define UART_IRQ // TODO
#else
#define UART_IRQ 10
#endif

// 帮助
#define MAX(a, b) ((a) > (b) ? (a) : (b))                               // 取大
#define MIN(a, b) ((a) < (b) ? (a) : (b))                               // 取小
#define ALIGN_UP(addr, refer) (((addr) + (refer) - 1) & ~((refer) - 1)) // 向上对齐
#define ALIGN_DOWN(addr, refer) ((addr) & ~((refer) - 1))               // 向下对齐

typedef struct cpu
{
    int noff;      // 关中断的深度
    int origin;    // 第一次关中断前的状态
    proc_t *proc;  // cpu上运行的进程
    context_t ctx; // 内核自身上下文
} cpu_t;

// 控制台: 在UART之上提供行缓冲的输入输出 (console.c)
#define CONSOLE_INPUT_BUF 128

typedef struct console
{
    spinlock_t lk;
    char buf[CONSOLE_INPUT_BUF]; // 环形输入缓冲区
    int read_idx;                // 读者已消费到的位置
    int writ_idx;                // 已提交(按下回车)的位置, [read_idx, writ_idx)可读
    int edit_idx;                // 正在编辑的位置, [writ_idx, edit_idx)是未提交的当前行
    bool raw;                    // 原始模式: 内核不做行编辑和回显, 收到的字节立即交给读者
    int raw_owner;               // 设置原始模式的进程pid, 它退出时自动恢复行模式
    int timed_waiters;           // 正在cons_wait中带超时等待的进程数 (时钟滴答时需要叫醒它们检查超时)
    int fg_pgid;                 // 前台进程组: 行模式下的Ctrl-C把SIGINT发给它 (0表示没有, shell用tcsetpgrp设置)
} console_t;
