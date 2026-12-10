/*
 * 信号与进程组 (Astra拓展)
 *
 * 思路与Unix相同, 分成「发送」和「投递」两步:
 *   发送 proc_signal: 只在目标进程上标记 sig_pending, 如果它在睡眠就叫醒它。
 *       发送者不碰目标的用户态现场, 因为目标可能正在别的核上运行, 或者正在内核里持有锁。
 *   投递 signal_deliver: 目标进程自己在返回用户态之前 (trap_user_return) 检查 sig_pending:
 *       - 默认动作: 终止, 退出码 128 + 信号号
 *       - 忽略: 丢弃
 *       - 用户处理函数: 把当前用户现场 (寄存器和pc) 压到用户栈上 (sigframe),
 *         改写trapframe, 让进程「回到」用户态时从处理函数开始执行, 返回地址是__sigreturn桩代码;
 *         桩代码调用sigreturn, 内核从用户栈恢复现场, 进程回到被打断的地方继续执行。
 *
 * 可中断的等待 (管道、控制台、sleep、wait) 在 proc_signal_pending 为真时提前返回,
 * 于是系统调用结束、返回用户态, 信号得到投递。原来的kill就是发送SIGKILL。
 *
 * 进程组: 每个进程有pgid, fork继承。shell把一行命令启动的进程放进同一个组,
 * 控制台记录前台进程组, Ctrl-C把SIGINT发给这个组的全部进程 (见lib/console.c)。
 */
#include "mod.h"

extern proc_t proc_list[N_PROC]; /* proc.c */

/* 信号号是否合法 (0号保留给「只检查进程是否存在」) */
static bool sig_valid(int sig)
{
	return sig > 0 && sig < NSIG;
}

/* 有需要立即处理的信号吗: 待处理且没有被屏蔽 (SIGKILL永远不会被屏蔽); 调用者持有p->lk */
static bool sig_deliverable(proc_t *p)
{
	return (p->sig_pending & ~p->sig_blocked) != 0;
}

/*
	给进程p发送信号sig (调用者持有p->lk)
	被忽略的信号直接丢弃 (SIGKILL不能被忽略); 目标在睡眠就叫醒它, 等待循环发现有信号后提前返回
	和原来的kill一样, 磁盘I/O、睡眠锁的等待被叫醒后会发现条件不满足而继续等待 (不可中断)
*/
static void signal_send(proc_t *p, int sig)
{
	if (sig != SIGKILL && p->sig_handler[sig] == SIG_IGN)
		return;
	p->sig_pending |= SIG_BIT(sig);
	if (p->state == SLEEPING && sig_deliverable(p)) {
		p->state = RUNNABLE;
		sched_make_runnable(p, SCHED_WAKEUP);
	}
}

/*
	发送信号 (sys_kill)
	pid > 0: 发给这个进程; pid < 0: 发给进程组 -pid 的全部进程
	sig == 0 不发送, 只检查目标是否存在
	1号进程 (proczero, 所有孤儿的收养者) 不接收信号
	成功 (至少有一个目标) 返回0, 否则返回-1
*/
int proc_signal(int pid, int sig)
{
	if (sig != 0 && !sig_valid(sig))
		return -1;
	if (pid == 0 || pid == 1 || pid == -1)
		return -1;

	int found = 0;
	for (int i = 0; i < N_PROC; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		bool match = p->state != UNUSED && p->state != ZOMBIE && p->pid != 1 &&
			     (pid > 0 ? p->pid == pid : p->pgid == -pid);
		if (match) {
			found++;
			if (sig != 0)
				signal_send(p, sig);
		}
		spinlock_release(&p->lk);
		if (match && pid > 0)
			break;
	}
	return found > 0 ? 0 : -1;
}

/* 可中断的等待循环用它判断是否应该提前返回 (原来的proc_killed) */
bool proc_signal_pending(proc_t *p)
{
	if (p == NULL)
		return false;
	spinlock_acquire(&p->lk);
	bool r = sig_deliverable(p);
	spinlock_release(&p->lk);
	return r;
}

/*
	返回用户态之前调用: 投递一个信号 (一次只投递一个, 其余的在之后返回用户态时依次投递;
	处理函数通过sigreturn返回时也会经过trap_user_return)
	必须在关中断之前调用: 写用户栈可能触发懒分配/写时复制/栈增长
*/
void signal_deliver(void)
{
	proc_t *p = myproc();

	spinlock_acquire(&p->lk);
	uint32 ready = p->sig_pending & ~p->sig_blocked;
	if (ready == 0) {
		spinlock_release(&p->lk);
		return;
	}
	/* SIGKILL优先, 其余按编号从小到大 */
	int sig = (ready & SIG_BIT(SIGKILL)) ? SIGKILL : 1;
	while (!(ready & SIG_BIT(sig)))
		sig++;
	p->sig_pending &= ~SIG_BIT(sig);
	uint64 handler = sig == SIGKILL ? SIG_DFL : p->sig_handler[sig];
	uint64 restorer = p->sig_restorer;
	uint32 old_blocked = p->sig_blocked;
	spinlock_release(&p->lk);

	if (handler == SIG_IGN) /* 发送之后才改成忽略的 */
		return;
	if (handler == SIG_DFL)
		proc_exit(128 + sig); /* 本项目实现的信号默认动作都是终止 */

	/* 用户处理函数: 把现场压到用户栈上 (16字节对齐, RISC-V调用约定要求) */
	trapframe_t *tf = p->tf;
	sigframe_t frame;
	memmove(frame.regs, &tf->ra, sizeof(frame.regs));
	frame.epc = tf->user_to_kern_epc;
	frame.blocked = old_blocked;
	frame.sig = sig;

	uint64 sp = (tf->sp - sizeof(frame)) & ~0xFul;
	if (sp >= tf->sp || uvm_copyout(p->pgtbl, sp, (uint64)&frame, sizeof(frame)) < 0) {
		/* 用户栈已经不可用, 无法运行处理函数: 按默认动作终止 */
		printf("signal %d: cannot push signal frame, process %d killed\n", sig, p->pid);
		proc_exit(128 + sig);
	}

	/* 改写现场: 从handler(sig)开始执行, 返回地址是__sigreturn, 处理期间屏蔽同一信号 */
	tf->sp = sp;
	tf->user_to_kern_epc = handler;
	tf->a0 = sig;
	tf->ra = restorer;

	spinlock_acquire(&p->lk);
	p->sig_blocked |= SIG_BIT(sig);
	spinlock_release(&p->lk);
}

/*
	sigreturn: 处理函数返回后由__sigreturn调用, 此时sp指向deliver压入的sigframe
	恢复全部用户寄存器、pc和屏蔽位图; 返回恢复出来的a0
	(syscall()会把返回值写进a0, 直接返回原值才不会覆盖被打断时的a0)
	sigframe在用户栈上, 用户可以改写它, 但这里只恢复用户自己本来就能设置的寄存器, 不涉及内核状态
*/
uint64 signal_return(void)
{
	proc_t *p = myproc();
	trapframe_t *tf = p->tf;
	sigframe_t frame;

	if (uvm_copyin(p->pgtbl, (uint64)&frame, tf->sp, sizeof(frame)) < 0) {
		printf("sigreturn: bad signal frame, process %d killed\n", p->pid);
		proc_exit(128 + SIGKILL);
	}
	memmove(&tf->ra, frame.regs, sizeof(frame.regs));
	tf->user_to_kern_epc = frame.epc;

	spinlock_acquire(&p->lk);
	p->sig_blocked = frame.blocked & ~SIG_BIT(SIGKILL);
	spinlock_release(&p->lk);
	return tf->a0;
}

/*
	设置信号的处理方式 (sys_signal)
	handler: SIG_DFL / SIG_IGN / 用户函数地址; restorer: 用户态__sigreturn的地址
	返回原来的处理方式; SIGKILL或非法信号返回-1
	改成忽略时, 已经在等待处理的这个信号也一并丢弃
*/
int64 signal_set_handler(int sig, uint64 handler, uint64 restorer)
{
	if (!sig_valid(sig) || sig == SIGKILL)
		return -1;
	proc_t *p = myproc();
	spinlock_acquire(&p->lk);
	uint64 old = p->sig_handler[sig];
	p->sig_handler[sig] = handler;
	if (handler != SIG_DFL && handler != SIG_IGN)
		p->sig_restorer = restorer;
	if (handler == SIG_IGN)
		p->sig_pending &= ~SIG_BIT(sig);
	spinlock_release(&p->lk);
	return (int64)old;
}

/*
	fork: 子进程继承处理方式、屏蔽位图和进程组, 不继承待处理的信号 (调用者持有child->lk)
	这里不拿parent->lk: 进程表其他地方的加锁顺序是「父 -> 子」, 持有子锁再拿父锁会形成反序。
	读到的字段只有父进程自己会修改 (此刻它正在执行fork), pgid另外只会被它的父进程整体改写一次, 读到新旧值都正确
*/
void signal_fork(proc_t *parent, proc_t *child)
{
	memmove(child->sig_handler, parent->sig_handler, sizeof(child->sig_handler));
	child->sig_restorer = parent->sig_restorer;
	child->sig_blocked = parent->sig_blocked;
	child->pgid = parent->pgid;
	child->sig_pending = 0;
}

/* exec成功后: 新程序里没有原来的处理函数, 用户处理函数恢复为默认; 忽略的保持忽略 (与POSIX一致) */
void signal_exec(proc_t *p)
{
	spinlock_acquire(&p->lk);
	for (int i = 0; i < NSIG; i++)
		if (p->sig_handler[i] != SIG_IGN)
			p->sig_handler[i] = SIG_DFL;
	p->sig_restorer = 0;
	spinlock_release(&p->lk);
}

/*
	设置进程组 (sys_setpgid)
	pid == 0 表示自己; pgid == 0 表示以目标的pid作为组号 (新建一个组)
	只能设置自己或者自己的子进程
	shell在fork之后父子两边各调用一次, 无论谁先运行, 子进程exec之前都已经在新组里
*/
int proc_setpgid(int pid, int pgid)
{
	proc_t *me = myproc();
	if (pid == 0)
		pid = me->pid;
	if (pgid == 0)
		pgid = pid;
	if (pid < 0 || pgid < 0)
		return -1;

	for (int i = 0; i < N_PROC; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		if (p->pid == pid && p->state != UNUSED && p->state != ZOMBIE &&
		    (p == me || p->parent == me)) {
			p->pgid = pgid;
			spinlock_release(&p->lk);
			return 0;
		}
		spinlock_release(&p->lk);
	}
	return -1;
}
