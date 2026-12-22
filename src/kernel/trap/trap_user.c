/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab4 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"
#include "../../user/lib/syscall_num.h"

// in trampoline.S
extern char trampoline[];  // 内核和用户切换的代码
extern char user_vector[]; // 用户触发陷阱进入内核
extern char user_return[]; // 内核处理完毕返回用户

// in trap.S
extern char kernel_vector[]; // 内核态trap处理流程, 进入内核后应当切换中断处理入口

// in trap_kernel.c
extern char *interrupt_info[16]; // 中断错误信息
extern char *exception_info[16]; // 异常错误信息

// 在user_vector()里面调用
// 用户态trap处理的核心逻辑
void trap_user_handler()
{
    panic_check(); // 别的核panic后用IPI通知到这里

    // 断言 trap 来自 U-mode
    assert((r_sstatus() & SSTATUS_SPP) == 0 , "trap not from U-mode");

    // 此时已处于 S-mode , 因此在 S-mode 的 trap 应该进入 kernel_vector
    w_stvec((uint64)kernel_vector);

    proc_t *proc = myproc();
    proc->tf->user_to_kern_epc = r_sepc();

    uint64 sepc = r_sepc();
    uint64 stval = r_stval();
    uint64 scause = r_scause();

    uint64 trap_id = scause & ~(1ULL << 63);

    if (scause & 0x8000000000000000ul)
    {
        // 中断
        switch (trap_id) // 中断产生原因分类
        {
            case 9:
                external_interrupt_handler();
                if (sched_should_preempt(proc)) // 外设中断可能唤醒了优先级更高的进程
                    proc_yield();
                break;

            case 1: // S-mode软件中断: 其他核发来的IPI, 通知这个核重新考虑调度
                w_sip(r_sip() & ~2UL);
                if (sched_should_preempt(proc))
                    proc_yield();
                break;

            case 5:
                timer_interrupt_handler();
                if (sched_tick(proc))
                    proc_yield();
                break;

            default: // 例外处理
                printf("\nunexpected interrupt: %s\n", trap_id < 16 ? interrupt_info[trap_id] : "unknown interrupt");
                printf("trap_id = %x, sepc = %x, stval = %x\n", trap_id, sepc, stval);
                panic("trap_user_handler");
        }
    }
    else{
        // 异常
        switch (trap_id) // 异常产生原因分类
        {
                        case 13 :
            case 15 : {
                // 懒分配 / 写时复制 / 用户栈增长: 处理完以后返回用户态重新执行出错的指令
                // 无法处理说明是非法访问, 按用户异常处理
                int ret = uvm_fault(proc , stval , trap_id == 15);
                if (ret == 0)
                    break;
                if (ret == UVM_NOMEM) {
                    // 内存不足: 与非法访问一样只终止这个进程, 但要说清楚原因 (Astra拓展十)
                    printf("\nprocess %d killed: out of memory (page fault at %p)\n", proc->pid, stval);
                    proc_exit(-1);
                    break;
                }
                goto user_fault;
            }

            case 8: {
                // 先让epc指向ecall的下一条指令, 再处理系统调用
                // 这样exec可以在系统调用内部直接把epc改成新程序的入口
                proc->tf->user_to_kern_epc += 4;
                syscall();
                break;
            }

            default: // 例外处理
            user_fault:
                printf("\nunexpected exception: %s\n", trap_id < 16 ? exception_info[trap_id] : "unknown exception");
                printf("trap_id = %x, sepc = %x, stval = %x\n", trap_id, sepc, stval);
                printf("process %d killed\n", proc->pid);
                // 用户程序出错只终止它自己, 内核继续运行
                proc_exit(-1);
                break;
        }
    }

    trap_user_return();
}

// 调用user_return()
// 内核态返回用户态
void trap_user_return()
{
    // 把 CPU 从“使用内核页表和内核栈执行内核代码”，转换为“使用用户页表和用户栈执行用户代码”
    // 准备第一次进入用户态或者是返回用户态，设定下一次陷入时怎么办

    // 投递信号 (见proc/signal.c): 默认动作在这里终止进程, 有处理函数时改写trapframe让进程从处理函数开始执行
    // 要在关中断之前做: 往用户栈写sigframe可能触发懒分配/写时复制/栈增长
    signal_deliver();

    intr_off();
    proc_t *proc = myproc();

    proc->tf->user_to_kern_satp = r_satp();
    proc->tf->user_to_kern_sp = proc->kstack + KSTACK_SIZE;
    proc->tf->user_to_kern_trapvector = (uint64)trap_user_handler;
    proc->tf->user_to_kern_hartid = r_tp();

    icache_sync();     // 有新代码写入过内存: 本核取指令前先fence.i
    fpu_restore(proc); // 离开过CPU的进程: 重新装入浮点寄存器, 并让sstatus.FS从Clean开始

    // stvec 寄存器保存陷入内核后执行的函数/指令的地址
    // 即指定了发生 trap 时进入 user_vector 函数
    // user_vector 函数内会调用 trap_user_handler 函数
    w_stvec(TRAMPOLINE + ((uint64)user_vector - (uint64)trampoline));

    // sepc 寄存器保存陷入内核结束后回到用户态时，执行的指令/函数
    w_sepc(proc->tf->user_to_kern_epc);

    // sstatus 寄存器保存回到用户态后的权限状态
    uint64 status = r_sstatus();
    status &= ~SSTATUS_SPP;
    status |= SSTATUS_SPIE;
    w_sstatus(status);

    // 需要计算 user_return 函数在页表中的虚拟地址，这里遵循：虚拟页表地址差等于物理页表地址差
    uint64 user_return_va = TRAMPOLINE + ((uint64)user_return - (uint64)trampoline);

    // 编码根页表的物理地址与分页格式
    uint64 user_satp = MAKE_SATP(proc->mm->pgtbl);

    // 执行 user_return 函数，通过虚拟地址调用
    // 每个线程的trapframe映射在自己的槽位上 (Astra拓展十二), user_return把它的地址放进sscratch
    ((void (*)(uint64, uint64))user_return_va)(proc->tf_va, user_satp);
}