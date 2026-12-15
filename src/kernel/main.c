/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "arch/mod.h"
#include "lib/mod.h"
#include "mem/mod.h"
#include "trap/mod.h"
#include "proc/mod.h"
#include "fs/mod.h"
#include "net/mod.h"
#include "rust/mod.h"
//_entry_secondary是HSM启动其他hart的入口
extern void _entry_secondary(void);

static volatile int initialized = 0;

void main(void)
{
    uint64 hartid = r_tp();

    if (hartid == boot_hartid)
    {
        print_init();
        printf("cpu %d is booting with OpenSBI!\n", (int)hartid);
#ifdef ASTRA_RUST
        rust_init(); // Rust模块(src/kernel/rust)的入口, 打印一行确认C与Rust已链接在一起
#endif
        pmem_init();
        kvm_init();
        mmap_init();
        mm_init();
        virtio_disk_init();
        net_init();

        // trap中各个CPU共享的初始化: PLIC和系统时钟
        // 必须放在其他hart启动之前, 否则它们可能在初始化完成前就走进中断
        trap_kernel_init();
        proc_init();
        proc_make_first();

        __sync_synchronize();
        initialized = 1;

        for (uint64 id = FIRST_HART; id < NCPU; id++)
        {
            if (id == boot_hartid)
                continue;
            sbi_ret_t ret = sbi_hart_start(id, (uint64)_entry_secondary, 0);
            if (ret.error != SBI_SUCCESS)
            {
                printf("failed to start cpu %d: error %d\n",
                       (int)id, (int)ret.error);
                panic("sbi_hart_start");
            }
        }
    }
    else
    {
        while (!initialized)
            ;
        __sync_synchronize();
        printf("cpu %d is booting with OpenSBI!\n", (int)hartid);
    }

    // 以下初始化是每个CPU各自独有的
    kvm_inithart();
    w_scounteren(0x2); // 用户态可以读time寄存器
    trap_kernel_inithart();
    timer_init();

    if (hartid == boot_hartid)
        uart_enable_rx_interrupt();

    proc_scheduler();
}
