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

/*
    终端 (console.c、pty.c, Astra拓展十八)
    tty_table[0]是串口控制台, 其余是伪终端: 行编辑、回显、前台进程组、原始模式每个终端各有一份
*/
#define CONSOLE_INPUT_BUF 128   // 串口控制台的输入缓冲区
#define PTY_INPUT_BUF 1024      // 伪终端的输入、输出缓冲区 (大小都是2的幂, 下标取模时回绕不出错)
#define PTY_OUTPUT_BUF 4096
#define N_PTY 8
#define N_TTY (N_PTY + 1)

typedef struct tty
{
    spinlock_t lk;
    char *buf;                   // 环形输入缓冲区
    uint32 size;                 // 它的大小
    uint32 read_idx;             // 读者已消费到的位置
    uint32 writ_idx;             // 已提交(按下回车)的位置, [read_idx, writ_idx)可读
    uint32 edit_idx;             // 正在编辑的位置, [writ_idx, edit_idx)是未提交的当前行
    bool raw;                    // 原始模式: 内核不做行编辑和回显, 收到的字节立即交给读者
    int raw_owner;               // 设置原始模式的进程pid, 它退出时自动恢复行模式
    int timed_waiters;           // 带超时等待的进程数 (时钟滴答时需要叫醒它们检查超时)
    int fg_pgid;                 // 前台进程组: 行模式下的Ctrl-C把SIGINT发给它 (0表示没有, shell用tcsetpgrp设置)
    uint32 winsize;              // 窗口大小: 行数<<16 | 列数

    /* 以下只用于伪终端 */
    bool used;                   // 已经分配
    bool master_open;
    bool slave_open;
    bool hung;                   // 已经挂断: 读到结束, 写失败
    uint32 gen;                  // 每次释放加1, 用来识别过时的控制终端
    int leader;                  // 会话首进程的pid, 它退出时挂断; 0表示还没有
    char *out;                   // 环形输出缓冲区 (从端写和回显, 主端读)
    uint32 out_r, out_w;
} tty_t;
