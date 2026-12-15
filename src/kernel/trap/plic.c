/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab3 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// PLIC初始化
void plic_init()
{
    // 设置UART中断优先级
    *(volatile uint32 *)(PLIC_PRIORITY(UART_IRQ)) = 1;
    // 设置磁盘(virtio)中断优先级
    *(volatile uint32 *)(PLIC_PRIORITY(VIRTIO_IRQ)) = 1;
    // 设置网卡(virtio)中断优先级
    *(volatile uint32 *)(PLIC_PRIORITY(VIRTIO_NET_IRQ)) = 1;
}

// PLIC核心初始化
void plic_inithart()
{
    int hartid = mycpuid();
    volatile uint32 *enable = (volatile uint32 *)PLIC_SENABLE(hartid);
#ifdef VISIONFIVE2
    // 清零已有的中断使能
    for (int word = 0; word < 5; word++)
        enable[word] = 0;
#endif
    // 使能UART、磁盘和网卡的中断 (编号都小于32, 位于同一个32位寄存器内)
    enable[UART_IRQ / 32] |= 1u << (UART_IRQ % 32);
    enable[VIRTIO_IRQ / 32] |= 1u << (VIRTIO_IRQ % 32);
    enable[VIRTIO_NET_IRQ / 32] |= 1u << (VIRTIO_NET_IRQ % 32);
    // 设置响应阈值
    *(volatile uint32 *)PLIC_SPRIORITY(hartid) = 0;
}

// 获取中断号
int plic_claim(void)
{
    int hartid = mycpuid();
    int irq = *(volatile uint32 *)PLIC_SCLAIM(hartid);
    return irq;
}

// 确认该中断号对应中断已经完成
void plic_complete(int irq)
{
    int hartid = mycpuid();
    *(volatile uint32 *)PLIC_SCLAIM(hartid) = irq;
}