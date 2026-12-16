/*
 * 来源: 本项目原创，拓展七（信号）、拓展十一（作业控制）、拓展十二（线程）。GPL v2。
 * 参考: 语义依据 POSIX 与 Linux 公开文档 signal(7)、waitpid(2)；系统调用重新执行借鉴 Linux ERESTARTSYS 的思路。
 */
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
 *       sigframe也包含浮点寄存器: 处理函数可以使用浮点, 不影响被打断的代码。
 *
 * 可中断的等待 (管道、控制台、sleep、wait) 在 proc_signal_pending 为真时提前返回,
 * 于是系统调用结束、返回用户态, 信号得到投递。原来的kill就是发送SIGKILL。
 * 这些等待用 proc_sleep_intr 睡眠: 它在p->lk内再检查一次信号, 信号不会落在"检查"与"睡下"之间而丢失唤醒。
 *
 * 进程组: 每个进程有pgid, fork继承。shell把一行命令启动的进程放进同一个组,
 * 控制台记录前台进程组, Ctrl-C把SIGINT发给这个组的全部进程 (见lib/console.c)。
 *
 * 作业控制 (Astra拓展十一):
 *   - 停止信号 SIGSTOP / SIGTSTP (Ctrl-Z) / SIGTTIN (后台进程读控制台) 的默认动作是停止:
 *     投递时进程把自己设为STOPPED并让出CPU (proc_stop), 父进程用waitpid(WAIT_UNTRACED)可以得知。
 *   - SIGCONT 在发送时就生效: 把STOPPED的进程放回就绪队列, 并丢弃还没投递的停止信号;
 *     反过来, 发送停止信号时丢弃还没投递的SIGCONT。SIGKILL也能叫醒被停止的进程, 让它退出。
 *   - 系统调用的重新执行: 进程在等待键盘输入时按下Ctrl-Z, 等待被打断、系统调用返回。
 *     如果这个信号的结果是停止, 那么继续运行之后应当接着等, 而不是让程序看到"读到0个字节"。
 *     可中断的等待在放弃时(还没有做任何事)调用proc_mark_interrupted; 投递停止信号时把pc退回到ecall、
 *     恢复a0, 进程继续运行后重新执行这个系统调用 (相当于Linux的ERESTARTSYS)。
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

static int signal_to_live_thread(proc_t *leader, int sig);
static void group_continue(proc_t *leader);
static void group_stop_others(proc_t *p, int sig);

static bool sig_is_stop(int sig)
{
	return (SIG_BIT(sig) & SIG_STOP_MASK) != 0;
}

/* 停止的进程继续运行 (调用者持有p->lk) */
static void proc_continue(proc_t *p)
{
	if (p->state == STOPPED) {
		p->state = RUNNABLE;
		sched_make_runnable(p, SCHED_WAKEUP);
	}
}

/*
	给进程p发送信号sig (调用者持有p->lk)
	被忽略的信号直接丢弃 (SIGKILL、SIGSTOP不能被忽略); 目标在睡眠就叫醒它, 等待循环发现有信号后提前返回
	和原来的kill一样, 磁盘I/O、睡眠锁的等待被叫醒后会发现条件不满足而继续等待 (不可中断)
	作业控制: SIGCONT在发送时就让被停止的进程继续; SIGKILL也叫醒被停止的进程
*/
void signal_send_locked(proc_t *p, int sig)
{
	if (sig == SIGCONT) {
		p->sig_pending &= ~SIG_STOP_MASK; /* 还没投递的停止信号作废 */
		p->cont_seen = true;              /* 已经取出、正要停止的也作废 (proc_stop检查) */
		proc_continue(p);
		if (p->sig_handler[sig] == SIG_DFL || p->sig_handler[sig] == SIG_IGN)
			return; /* 默认动作就是继续, 已经完成了 */
	} else if (sig_is_stop(sig)) {
		p->sig_pending &= ~SIG_BIT(SIGCONT);
	}
	if (sig != SIGKILL && sig != SIGSTOP && p->sig_handler[sig] == SIG_IGN)
		return;
	if (sig == SIGWINCH && p->sig_handler[sig] == SIG_DFL) /* 默认忽略: 不打断任何等待 */
		return;
	p->sig_pending |= SIG_BIT(sig);
	if (p->state == SLEEPING && sig_deliverable(p)) {
		p->state = RUNNABLE;
		sched_make_runnable(p, SCHED_WAKEUP);
	}
	if (sig == SIGKILL)
		proc_continue(p);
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

	/*
		多线程 (Astra拓展十二): 发给进程的信号由其中一个线程处理 -- 组长, 组长已经退出(僵尸)时是组里任意一个活着的线程;
		进程组信号同样每个进程只发一次。SIGCONT则让进程的所有线程继续 (见group_continue)
	*/
	int found = 0;
	proc_t *cont[N_PROC];
	int ncont = 0;
	for (int i = 0; i < N_PROC; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		proc_t *leader = p->leader;
		bool alive = p->state != UNUSED && p->state != ZOMBIE;
		bool match = p->state != UNUSED && p->pid != 1 && (pid > 0 ? p->pid == pid : p->pgid == -pid);
		/* 进程组信号: 组长还活着时由它代表整个进程 (读组长的状态不加它的锁: 只用来挑选接收者) */
		if (match && pid < 0 && leader != NULL && leader != p && leader->state != ZOMBIE && leader->state != UNUSED)
			match = false;
		if (match && !alive) {
			match = false;
			/* 指定pid的是已经退出的组长, 但进程里还有线程: 交给一个活着的线程 */
			if (pid > 0 && leader == p && p->nlive > 0) {
				spinlock_release(&p->lk);
				return signal_to_live_thread(p, sig);
			}
		}
		if (match) {
			found++;
			if (sig != 0)
				signal_send_locked(p, sig);
			if (sig == SIGCONT && leader != NULL)
				cont[ncont++] = leader;
		}
		spinlock_release(&p->lk);
		if (match && pid > 0)
			break;
	}
	for (int i = 0; i < ncont; i++)
		group_continue(cont[i]);
	return found > 0 ? 0 : -1;
}

/* 发给组长已经退出的进程: 找组里一个活着的线程接收 */
static int signal_to_live_thread(proc_t *leader, int sig)
{
	for (int i = 0; i < N_PROC; i++) {
		proc_t *q = &proc_list[i];
		if (q->leader != leader || q == leader)
			continue;
		spinlock_acquire(&q->lk);
		bool ok = q->leader == leader && q->state != UNUSED && q->state != ZOMBIE;
		if (ok && sig != 0)
			signal_send_locked(q, sig);
		spinlock_release(&q->lk);
		if (ok) {
			if (sig == SIGCONT)
				group_continue(leader);
			return 0;
		}
	}
	return -1;
}

/* SIGCONT: 进程的所有线程都继续, 还没投递的停止信号作废 */
static void group_continue(proc_t *leader)
{
	for (int i = 0; i < N_PROC; i++) {
		proc_t *q = &proc_list[i];
		if (q->leader != leader)
			continue;
		spinlock_acquire(&q->lk);
		if (q->leader == leader && q->state != UNUSED && q->state != ZOMBIE) {
			q->sig_pending &= ~SIG_STOP_MASK;
			q->cont_seen = true;
			proc_continue(q);
		}
		spinlock_release(&q->lk);
	}
}

/*
	一个线程因为停止信号而停止时, 整个进程都要停止: 把同一个信号转发给组里其他线程 (Astra拓展十二)
	转发的信号带group_stop标记, 收到的线程停止时不再转发
*/
static void group_stop_others(proc_t *p, int sig)
{
	proc_t *leader = p->leader;
	for (int i = 0; i < N_PROC; i++) {
		proc_t *q = &proc_list[i];
		if (q == p || q->leader != leader)
			continue;
		spinlock_acquire(&q->lk);
		if (q->leader == leader && q->state != UNUSED && q->state != ZOMBIE && q->state != STOPPED) {
			q->group_stop = true;
			signal_send_locked(q, sig);
		}
		spinlock_release(&q->lk);
	}
}

/*
	可中断的等待因为信号而放弃, 并且这次系统调用还没有做任何事 (没有读到/写出数据):
	如果信号的结果是停止, 进程继续运行后重新执行这个系统调用 (见signal_deliver)
*/
void proc_mark_interrupted(void)
{
	proc_t *p = myproc();
	if (p != NULL)
		p->sys_intr = true;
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
	trapframe_t *tf = p->tf;
	/* 上一次系统调用能否重新执行: 只在紧接着系统调用的这一次投递中有效 */
	bool restart = p->sys_restart;
	p->sys_restart = false;

	int sig;
	uint64 handler, restorer;
	uint32 old_blocked;
	for (;;) {
		spinlock_acquire(&p->lk);
		uint32 ready = p->sig_pending & ~p->sig_blocked;
		if (ready == 0) {
			spinlock_release(&p->lk);
			return;
		}
		/* SIGKILL优先, 其余按编号从小到大 */
		sig = (ready & SIG_BIT(SIGKILL)) ? SIGKILL : 1;
		while (!(ready & SIG_BIT(sig)))
			sig++;
		p->sig_pending &= ~SIG_BIT(sig);
		bool forwarded = false;
		if (sig_is_stop(sig)) {
			p->cont_seen = false; /* 从这里开始到真正停止之间收到的SIGCONT会取消这次停止 */
			forwarded = p->group_stop;
			p->group_stop = false;
		}
		handler = (sig == SIGKILL || sig == SIGSTOP) ? SIG_DFL : p->sig_handler[sig];
		restorer = p->sig_restorer;
		old_blocked = p->sig_blocked;
		spinlock_release(&p->lk);

		if (handler == SIG_IGN) /* 发送之后才改成忽略的 */
			continue;
		if (handler != SIG_DFL)
			break; /* 用户处理函数, 见下面 */
		if (sig == SIGCONT || sig == SIGWINCH)
			continue; /* SIGCONT的默认动作是继续, 发送时已经完成; SIGWINCH默认忽略 */
		if (!sig_is_stop(sig))
			proc_exit(128 + sig); /* 其余信号的默认动作都是终止 */

		/* 停止: 被打断的系统调用在继续运行后重新执行 (pc退回到ecall, 恢复第一个参数) */
		if (restart) {
			tf->a0 = p->sys_a0;
			tf->user_to_kern_epc -= 4;
			restart = false;
		}
		if (!forwarded && p->leader != NULL && p->leader->nlive > 1)
			group_stop_others(p, sig); /* 整个进程停止 */
		proc_stop(sig);
		/* 被SIGCONT或SIGKILL叫醒: 继续检查待处理的信号 */
	}

	/* 用户处理函数: 把现场压到用户栈上 (16字节对齐, RISC-V调用约定要求) */
	sigframe_t frame;
	memmove(frame.regs, &tf->ra, sizeof(frame.regs));
	frame.epc = tf->user_to_kern_epc;
	frame.blocked = old_blocked;
	frame.sig = sig;
	fpu_save(p); /* 处理函数可能使用浮点, 被打断的代码的浮点寄存器也要保存 */
	frame.fpu = p->fpu;

	uint64 sp = (tf->sp - sizeof(frame)) & ~0xFul;
	if (sp >= tf->sp || uvm_copyout(p->mm->pgtbl, sp, (uint64)&frame, sizeof(frame)) < 0) {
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

	if (uvm_copyin(p->mm->pgtbl, (uint64)&frame, tf->sp, sizeof(frame)) < 0) {
		printf("sigreturn: bad signal frame, process %d killed\n", p->pid);
		proc_exit(128 + SIGKILL);
	}
	memmove(&tf->ra, frame.regs, sizeof(frame.regs));
	tf->user_to_kern_epc = frame.epc;
	p->fpu = frame.fpu;
	p->fpu.fcsr &= 0xff; /* 其余位是保留的 */
	p->fpu_in_mem = true;

	spinlock_acquire(&p->lk);
	p->sig_blocked = frame.blocked & ~(SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP));
	spinlock_release(&p->lk);
	return tf->a0;
}

/*
	设置信号的处理方式 (sys_signal)
	handler: SIG_DFL / SIG_IGN / 用户函数地址; restorer: 用户态__sigreturn的地址
	返回原来的处理方式; SIGKILL、SIGSTOP或非法信号返回-1
	改成忽略时, 已经在等待处理的这个信号也一并丢弃
*/
int64 signal_set_handler(int sig, uint64 handler, uint64 restorer)
{
	if (!sig_valid(sig) || sig == SIGKILL || sig == SIGSTOP)
		return -1;
	proc_t *p = myproc();
	spinlock_acquire(&p->lk);
	uint64 old = p->sig_handler[sig];
	spinlock_release(&p->lk);
	/* 处理方式属于整个进程: 组里每个线程都改 (Astra拓展十二) */
	for (int i = 0; i < N_PROC; i++) {
		proc_t *q = &proc_list[i];
		if (q->leader != p->leader)
			continue;
		spinlock_acquire(&q->lk);
		if (q->leader == p->leader && q->state != UNUSED) {
			q->sig_handler[sig] = handler;
			if (handler != SIG_DFL && handler != SIG_IGN)
				q->sig_restorer = restorer;
			if (handler == SIG_IGN)
				q->sig_pending &= ~SIG_BIT(sig);
		}
		spinlock_release(&q->lk);
	}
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
	child->ctty = parent->ctty;
	child->ctty_gen = parent->ctty_gen;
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
		pid = me->leader->pid; /* 自己所在的进程 */
	if (pgid == 0)
		pgid = pid;
	if (pid < 0 || pgid < 0)
		return -1;

	proc_t *target = NULL;
	for (int i = 0; i < N_PROC && target == NULL; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		if (p->pid == pid && p->state != UNUSED && p->state != ZOMBIE &&
		    (p->leader == me->leader || p->parent == me->leader))
			target = p->leader;
		spinlock_release(&p->lk);
	}
	if (target == NULL)
		return -1;
	/* 进程组属于整个进程: 组里每个线程都改 (Astra拓展十二) */
	for (int i = 0; i < N_PROC; i++) {
		proc_t *q = &proc_list[i];
		if (q->leader != target)
			continue;
		spinlock_acquire(&q->lk);
		if (q->leader == target && q->state != UNUSED)
			q->pgid = pgid;
		spinlock_release(&q->lk);
	}
	return 0;
}

/* 把调用者所在进程的控制终端设为tty (sys_ttyctl, Astra拓展十八) */
void proc_set_ctty(int tty, uint32 gen)
{
	proc_t *leader = myproc()->leader;
	for (int i = 0; i < N_PROC; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		if (p->state != UNUSED && p->leader == leader) {
			p->ctty = tty;
			p->ctty_gen = gen;
		}
		spinlock_release(&p->lk);
	}
}

/*
	给控制终端是tty的所有进程发信号 (伪终端挂断与强制结束, Astra拓展十八), 返回进程数
	SIGHUP每个进程发一次, 被停止的进程同时继续运行, 否则永远处理不到它
*/
int proc_tty_signal(int tty, uint32 gen, int sig)
{
	int found = 0;
	for (int i = 0; i < N_PROC; i++) {
		proc_t *p = &proc_list[i];
		spinlock_acquire(&p->lk);
		if (p->state != UNUSED && p->state != ZOMBIE && p->pid != 1 && p->ctty == tty && p->ctty_gen == gen) {
			bool first = p->leader == p || p->leader->state == ZOMBIE;
			if (first)
				found++;
			if (sig == SIGKILL || (sig != 0 && first))
				signal_send_locked(p, sig);
			if (sig == SIGHUP)
				signal_send_locked(p, SIGCONT);
		}
		spinlock_release(&p->lk);
	}
	return found;
}
