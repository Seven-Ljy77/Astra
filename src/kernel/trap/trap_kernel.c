/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab3 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// 中断信息
char *interrupt_info[16] = {
    "U-mode software interrupt", // 0
    "S-mode software interrupt", // 1
    "reserved-1",                // 2
    "M-mode software interrupt", // 3
    "U-mode timer interrupt",    // 4
    "S-mode timer interrupt",    // 5
    "reserved-2",                // 6
    "M-mode timer interrupt",    // 7
    "U-mode external interrupt", // 8
    "S-mode external interrupt", // 9
    "reserved-3",                // 10
    "M-mode external interrupt", // 11
    "reserved-4",                // 12
    "reserved-5",                // 13
    "reserved-6",                // 14
    "reserved-7",                // 15
};

// 异常信息
char *exception_info[16] = {
    "Instruction address misaligned", // 0
    "Instruction access fault",       // 1
    "Illegal instruction",            // 2
    "Breakpoint",                     // 3
    "Load address misaligned",        // 4
    "Load access fault",              // 5
    "Store/AMO address misaligned",   // 6
    "Store/AMO access fault",         // 7
    "Environment call from U-mode",   // 8
    "Environment call from S-mode",   // 9
    "reserved-1",                     // 10
    "Environment call from M-mode",   // 11
    "Instruction page fault",         // 12
    "Load page fault",                // 13
    "reserved-2",                     // 14
    "Store/AMO page fault",           // 15
};

// 实现位于 trap.S
// 它是完整的内核态trap处理流程
extern void kernel_vector();

// 初始化trap中各个核心共享的东西
void trap_kernel_init()
{
    // PLIC初始化
    plic_init();

    // 系统时钟创建
    timer_create();
}

// 初始化trap中各个核心独有的东西
void trap_kernel_inithart()
{
    // PLIC核心初始化
    plic_inithart();

    // 填写内核态中断处理函数
    w_stvec((uint64)kernel_vector);

    w_sie(r_sie() | SIE_SEIE);

    // 打开中断
    intr_on();
}

// 在kernel_vector()里面调用
// 内核态trap处理的核心逻辑
void trap_kernel_handler()
{
    panic_check(); // 别的核panic后用IPI通知到这里

    // 进入陷阱时，CPU 会自动填入这四个寄存器
    uint64 sepc = r_sepc();       // 记录了发生异常时的PC值
    uint64 sstatus = r_sstatus(); // 与特权模式和中断相关的状态信息
    uint64 scause = r_scause();   // 引发trap的原因
    uint64 stval = r_stval();     // 发生trap时保存的附加信息 (不同trap类型不一样)

    // 确认trap来自S-mode且此时trap处于关闭状态
    assert(sstatus & SSTATUS_SPP, "trap_kernel_handler: not from s-mode");
    assert(intr_get() == 0, "trap_kernel_handler: interreput enabled");

    int trap_id = scause & 0xf;

    /* 高位bit标识了是中断还是异常 */
    if (scause & 0x8000000000000000ul)
    {
        // 1-中断处理
        switch (trap_id) // 中断产生原因分类
        {
            case 9: {
                external_interrupt_handler();

                // 外设中断可能唤醒了一个优先级更高的进程 (比如等待键盘的shell)
                proc_t *p = myproc();
                if (p != NULL && p->state == RUNNING && sched_should_preempt(p))
                    proc_yield();
                break;
            }

            case 1: { // S-mode软件中断: 其他核发来的IPI, 通知这个核重新考虑调度
                w_sip(r_sip() & ~2UL);
                proc_t *p = myproc();
                if (p != NULL && p->state == RUNNING && sched_should_preempt(p))
                    proc_yield();
                break;
            }

            case 5: {
                timer_interrupt_handler();
            
                proc_t *p = myproc();
                if (p != NULL && p->state == RUNNING && sched_tick(p))
                    proc_yield();
            
                break;
            }

            default: // 例外处理
                panic_enter();
                printf("\nunexpected interrupt: %s\n", interrupt_info[trap_id]);
                printf("trap_id = %d, sepc = %p, stval = %p\n", trap_id, sepc, stval);
                panic("trap_kernel_handler");
        }
    }
    else
    {
        // 2-异常处理
        switch (trap_id) // 异常产生原因分类
        {

        default: // 例外处理
            panic_enter();
            printf("\nunexpected exception: %s\n", exception_info[trap_id]);
            printf("trap_id = %d, sepc = %p, stval = %p\n", trap_id, sepc, stval);
            panic("trap_kernel_handler");
        }
    }

    w_sepc(sepc);
    w_sstatus(sstatus);
}

// 外设中断处理 (基于PLIC): 识别并处理UART、磁盘和网卡中断
void external_interrupt_handler()
{
    int irq = plic_claim();

    switch (irq)
    {
        case UART_IRQ:
            uart_intr();
            break;
        case VIRTIO_IRQ:
            virtio_disk_intr();
            break;
        case VIRTIO_NET_IRQ:
            net_intr();
            break;

        default:
            break;
    }
    
    if (irq != 0)
        plic_complete(irq);
}

// 时钟中断处理 (当前内核的时钟源由OpenSBI设置)
void timer_interrupt_handler()
{
    // 触发时钟中断后，由启动核 来让全局共享的时钟的 ticks 加 1

    // 设置下一次时钟事件
    // 如果不设置, stimecmp会一直是一个过期的值, CPU处理完这次中断后会立刻再次响应同一个中断
    sbi_set_timer(r_time() + INTERVAL); // r_time() 可以读取当前硬件计数值 , interval 是设置的一个时钟中断触发的固定间隔

    // 只由启动核更新共享时钟。
    if (mycpuid() == boot_hartid)
        timer_update();
}
