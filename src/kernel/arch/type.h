/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once

#ifndef __ASSEMBLER__
/* 基本类型定义 */

typedef char int8;
typedef short int16;
typedef int int32;
typedef long long int64;
typedef unsigned char uint8;
typedef unsigned short uint16;
typedef unsigned int uint32;
typedef unsigned long long uint64;
typedef unsigned long long reg;

typedef struct sbi_ret
{
    int64 error;
    int64 value;
} sbi_ret_t;

typedef enum
{
    false = 0,
    true = 1
} bool;

#ifndef NULL
#define NULL ((void *)0)
#endif

extern uint64 boot_hartid;
#endif
/* OS 全局变量 */

#ifdef VISIONFIVE2
#define NCPU        // TODO
#define FIRST_HART  // TODO
#else
#define NCPU 2
#define FIRST_HART 0
#endif

/* SBI Hart State Management extension */
#define SBI_SUCCESS 0
#define SBI_EXT_HSM 0x48534D
#define SBI_HSM_HART_START 0
#define SBI_HSM_HART_STOP 1

/* SBI Timer extension */
#define SBI_EXT_TIME 0x54494D45
#define SBI_TIME_SET_TIMER 0

/* SBI RFENCE extension */
#define SBI_EXT_RFENCE 0x52464E43
#define SBI_RFENCE_FENCE_I 0
#define SBI_RFENCE_SFENCE_VMA 1

/* SBI IPI extension (发送处理器间中断, 对方hart收到S-mode软件中断) */
#define SBI_EXT_IPI 0x735049
#define SBI_IPI_SEND 0

/* SBI System Reset extension */
#define SBI_EXT_SRST 0x53525354
#define SBI_SRST_RESET 0


/* RISC-V 架构常量与宏定义 */

/* Supervisor Status Register (sstatus) */
#define SSTATUS_FS (3L << 13)       /* 浮点状态: Off / Initial / Clean / Dirty */
#define SSTATUS_FS_CLEAN (2L << 13) /* 寄存器与内存中保存的一致; 用户写浮点寄存器后硬件改成Dirty */
#define SSTATUS_FS_DIRTY (3L << 13)
#define SSTATUS_SPP (1L << 8)
#define SSTATUS_SPIE (1L << 5)
#define SSTATUS_UPIE (1L << 4)
#define SSTATUS_SIE (1L << 1)
#define SSTATUS_UIE (1L << 0)

/* Supervisor Interrupt Enable (sie) */
#define SIE_SEIE (1L << 9) /* S-mode 外设中断 */
#define SIE_STIE (1L << 5) /* S-mode 时钟中断 */
#define SIE_SSIE (1L << 1) /* S-mode 软件中断 */
