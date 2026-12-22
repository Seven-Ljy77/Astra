/*
 * 来源: 本项目原创。GPL v2。(panic与assert的接口来自ECNU-OSLAB-2026课程框架lab1, 原来在print.c中)
 * 参考: RISC-V ELF psABI 的栈帧指针约定。
 */
/*
    内核panic: 报错、打印调用栈、停下所有核

    原来的panic只打印一行, 然后自己死循环, 有三个问题:
    1. 另一个核继续运行, 继续改动内存和磁盘, 还会把输出冲掉;
    2. printf持锁期间发生panic, panic再调用printf去拿同一把锁, 锁的检查又触发panic, 无限递归;
    3. 只知道哪条assert失败, 不知道是谁调用的。
    现在: 第一个panic的核成为panic_hart, 之后只有它能输出 (不再拿printf的锁);
    其他核在三个地方发现panicked而停下: 收到IPI进入trap时、自旋等锁时、向UART输出时。
*/
#include "mod.h"

extern char KERNEL_DATA[]; // kernel.ld: 代码段的末尾
extern uint8 CPU_stack[];  // boot/start.c: 每个核的启动栈, 也是调度器的栈

volatile int panicked = 0;            // 已经有核panic了
static volatile int panic_hart = -1;  // 第一个panic的核

/* 停下当前核, 不再返回: 关掉全部中断来源, wfi不会再被叫醒 */
static void cpu_halt(void)
{
    intr_off();
    w_sie(0);
    while (1)
        asm volatile("wfi");
}

/* 别的核已经panic了就停下 (没有panic时只读一个变量) */
void panic_check(void)
{
    if (panicked && panic_hart != r_tp())
        cpu_halt();
}

/* 当前核正在处理panic: printf不再拿锁 (锁可能就在这个核或者已经停下的核手里) */
bool panic_owner(void)
{
    return panicked && panic_hart == r_tp();
}

/*
    沿着栈帧指针(s0)打印调用栈 (内核用-fno-omit-frame-pointer编译)
    fp指向这一帧的末尾: fp-8是返回地址, fp-16是调用者的fp
    只在当前栈(进程的内核栈, 或者这个核的启动栈)的范围内向高地址走, 返回地址必须落在内核代码段:
    栈已经被写坏时最多提前结束, 不会再次出错。地址用 scripts/backtrace.sh 换成函数名和行号
*/
static void backtrace(void)
{
    uint64 fp = (uint64)__builtin_frame_address(0);
    proc_t *p = myproc();
    uint64 low = (uint64)CPU_stack + r_tp() * PGSIZE;
    uint64 high = low + PGSIZE;
    if (p != NULL && fp > p->kstack && fp <= p->kstack + KSTACK_SIZE) {
        low = p->kstack;
        high = low + KSTACK_SIZE;
    }

    if (p != NULL)
        printf("backtrace (cpu %d, process %d %s):\n", (int)r_tp(), p->pid, p->name);
    else
        printf("backtrace (cpu %d, scheduler):\n", (int)r_tp());
    while (fp % 8 == 0 && fp >= low + 16 && fp <= high) {
        uint64 ra = *(uint64 *)(fp - 8);
        uint64 prev = *(uint64 *)(fp - 16);
        if (ra < KERNEL_BASE || ra >= (uint64)KERNEL_DATA)
            break;
        printf("  %x\n", ra);
        if (prev <= fp)
            break;
        fp = prev;
    }
}

/*
    成为panic_hart, 让其他核停下。panic会调用它;
    内核异常在打印sepc等信息之前也先调用它, 否则那几行会和别的核的输出混在一起
*/
void panic_enter(void)
{
    intr_off();
    int first = __sync_val_compare_and_swap(&panic_hart, -1, (int)r_tp());
    if (first == r_tp())
        return;
    if (first != -1)
        cpu_halt(); // 另一个核先panic了, 让它输出
    panicked = 1;
    __sync_synchronize();

    uint64 others = ((1ul << NCPU) - 1) & ~(1ul << r_tp());
    sbi_send_ipi(others, 0);
}

/* 报错并停机 */
void panic(const char *s)
{
    static bool reporting = false; // 只有panic_hart读写
    panic_enter();
    if (reporting) {
        /* 处理panic的过程中又出错: 只报告, 不再打印调用栈 */
        printf("\npanic again: %s\n", s);
        cpu_halt();
    }
    reporting = true;

    printf("\npanic! %s\n", s);
    backtrace();
    printf("all cpus halted\n");
    cpu_halt();
}

/* 如果不满足条件, 则调用panic */
void assert(bool condition, const char *warning)
{
    if (!condition)
        panic(warning);
}

/*
    panic的测试 (只在PANIC_TEST=1时编译, 由/test/panic通过sys_panictest触发, 见scripts/panictest.sh)
    1: 普通的panic   2: 内核访问没有映射的地址   3: 持有printf的锁时panic   4: 两个核同时等一把锁, 持有者panic
*/
int panic_test(int n)
{
#ifdef PANIC_TEST
    static spinlock_t lk;
    switch (n) {
    case 1:
        panic("panic test 1");
    case 2:
        *(volatile int *)0 = 1;
        break;
    case 3:
        print_lock_for_test();
        panic("panic test 3");
    case 4:
        if (lk.name == NULL)
            spinlock_init(&lk, "panic_test");
        spinlock_acquire(&lk); // 先到的核持锁等一会儿再panic, 后到的核停在自旋里
        for (uint64 t = r_time(); r_time() - t < 5 * INTERVAL; )
            ;
        panic("panic test 4");
    }
#endif
    (void)n;
    return -1;
}
