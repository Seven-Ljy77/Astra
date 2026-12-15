/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/*
 * 控制台: 在UART之上提供行缓冲的输入输出
 * 来源: 华东师范大学操作系统课程(ECNU-OSLAB-2026)教师提供的lab9框架, 逻辑参考MIT xv6的console.c
 */
#include "mod.h"
#include "../proc/mod.h"
#include "../trap/mod.h"

#define BACKSPACE 0x100
#define Ctrl(x) ((x)-'@')

static console_t cons;

void cons_init()
{
	spinlock_init(&cons.lk, "console");
	cons.read_idx = 0;
	cons.writ_idx = 0;
	cons.edit_idx = 0;
	cons.raw = false;
	cons.raw_owner = 0;
	cons.timed_waiters = 0;
	cons.fg_pgid = 0;
}

static void cons_putc(int c)
{
	if (c == BACKSPACE) {
		uart_putc_sync('\b');
		uart_putc_sync(' ');
		uart_putc_sync('\b');
	} else {
		uart_putc_sync(c);
	}
}

/* 数据输出: src -> UART */
uint32 cons_write(uint32 len, uint64 src, bool is_user_src)
{
	char tmp[64];
	uint32 write_len = 0, cut_len;
	proc_t *p = myproc();

	spinlock_acquire(&cons.lk);
	while (write_len < len)
	{
		cut_len = MIN(len-write_len, sizeof(tmp));
		if (is_user_src) {
			if (uvm_copyin(p->mm->pgtbl, (uint64)tmp, src, cut_len) < 0)
				break; // 用户地址非法: 只输出已经成功拷贝的部分
		} else
			memmove(tmp, (void*)src, cut_len);

		for (uint32 i = 0; i < cut_len; i++)
			cons_putc(tmp[i]);
		
		src += cut_len;
		write_len += cut_len;
	}
	spinlock_release(&cons.lk);

	return write_len;
}

/* 数据读取: cons.buf -> dst */
uint32 cons_read(uint32 len, uint64 dst, bool is_user_dst)
{
	uint32 read_len = 0;
	proc_t *p = myproc();
	char c;

	spinlock_acquire(&cons.lk);
	/*
		作业控制 (Astra拓展十一): 设置了前台进程组时, 不在前台的进程读控制台会和前台抢键盘输入,
		给它的进程组发送SIGTTIN (默认动作是停止), 等shell用fg把它放到前台、继续运行后重新读
		忽略SIGTTIN的进程 (例如shell自己) 照常读: 否则它会把"读到0个字节"当成文件结束
		(sig_handler只由进程自己修改, 这里读自己的不需要加锁)
	*/
	if (p != NULL && cons.fg_pgid != 0 && p->pgid != cons.fg_pgid && p->sig_handler[SIGTTIN] != SIG_IGN) {
		int pgid = p->pgid;
		spinlock_release(&cons.lk);
		proc_signal(-pgid, SIGTTIN);
		proc_mark_interrupted();
		return 0;
	}
	while (read_len < len)
	{
		// 原始模式: 已经读到数据, 缓冲区暂时空了就直接返回, 不等待更多输入
		if (cons.raw && read_len > 0 && cons.read_idx == cons.writ_idx)
			break;
		while (cons.read_idx == cons.writ_idx) {
			if (p != NULL && proc_signal_pending(p)) { // 有信号要处理 (例如Ctrl-C): 返回已经读到的部分
				spinlock_release(&cons.lk);
				if (read_len == 0)
					proc_mark_interrupted(); // 例如Ctrl-Z: 继续运行后重新读
				return read_len;
			}
			proc_sleep_intr(&cons.read_idx, &cons.lk);
		}
		
		c = cons.buf[cons.read_idx++ % CONSOLE_INPUT_BUF];

		// Ctrl-D是文件结束符(EOF): 如果这次read已经读到了数据, 把它留给下一次read(那次会返回0)
		if (c == Ctrl('D') && !cons.raw) {
			if (read_len > 0)
				cons.read_idx--;
			break;
		}

		if (is_user_dst) {
			if (uvm_copyout(p->mm->pgtbl, dst, (uint64)&c, 1) < 0)
				break; // 用户地址非法: 返回已经读到的部分
		} else
			memmove((void*)dst, &c, 1);
		
		dst++;
		read_len++;

		if (c == '\n' && !cons.raw)
			break;
	}
	spinlock_release(&cons.lk);

	return read_len;
}

/*
    数据输入: UART -> cons.buf
    行模式下的Ctrl-C (Astra拓展): 不放进缓冲区, 丢弃正在编辑的这一行, 回显^C,
    并向前台进程组发送SIGINT。原始模式下Ctrl-C和其他字节一样交给程序 (shell读命令行、vim自己处理)
    Ctrl-Z (作业控制, Astra拓展十一) 与Ctrl-C相同, 发送的是SIGTSTP
*/
void cons_edit(int c)
{
	int sig_pgid = 0, sig = 0;

	spinlock_acquire(&cons.lk);

	if (cons.raw) {
		// 原始模式: 不回显、不编辑 ('\r'仍然转换成'\n'), 字节直接交给读者, 由用户程序自己处理
		if (c != 0 && cons.edit_idx - cons.read_idx < CONSOLE_INPUT_BUF) {
			cons.buf[cons.edit_idx++ % CONSOLE_INPUT_BUF] = (c == '\r') ? '\n' : c;
			cons.writ_idx = cons.edit_idx;
			proc_wakeup(&cons.read_idx);
		}
		spinlock_release(&cons.lk);
		return;
	}

	switch (c)
	{
	case Ctrl('C'): // 中断前台进程组
	case Ctrl('Z'): // 停止前台进程组
		cons.edit_idx = cons.writ_idx; // 还没有提交的半行作废
		cons_putc('^');
		cons_putc(c == Ctrl('C') ? 'C' : 'Z');
		cons_putc('\n');
		sig_pgid = cons.fg_pgid;
		sig = c == Ctrl('C') ? SIGINT : SIGTSTP;
		break;

	case Ctrl('U'): // 删除当前行
		while (cons.edit_idx != cons.writ_idx &&
			cons.buf[(cons.edit_idx - 1) % CONSOLE_INPUT_BUF] != '\n')
		{
			cons.edit_idx--;
			cons_putc(BACKSPACE);
		}
		break;
	
	case Ctrl('H'): // 处理Backspace
	case '\x7f':
		if (cons.edit_idx != cons.writ_idx) {
			cons.edit_idx--;
			cons_putc(BACKSPACE);
		}
		break;

	default:
		if (c != 0 && cons.edit_idx - cons.read_idx < CONSOLE_INPUT_BUF) {
			if (c == '\r')
				c = '\n';
			
			if (c != Ctrl('D')) // EOF标记不回显
				cons_putc(c);

			cons.buf[cons.edit_idx++ % CONSOLE_INPUT_BUF] = c;

			// 唤醒读者的情况: 读到行尾 / 缓冲区已满
			if (c == '\n' || c == Ctrl('D') || cons.edit_idx == cons.read_idx + CONSOLE_INPUT_BUF) {
				cons.writ_idx = cons.edit_idx;
				proc_wakeup(&cons.read_idx);
			}
		}
		break;
	}

	spinlock_release(&cons.lk);

	/* 释放cons.lk之后再发信号: 发送要拿进程锁, 而进程退出时会在持有自己的锁之外调用cons_proc_exit, 避免锁序问题 */
	if (sig_pgid > 0)
		proc_signal(-sig_pgid, sig);
}

/* 设置前台进程组 (sys_tcsetpgrp); pgid为0表示没有前台进程组, Ctrl-C不发给任何进程 */
void cons_set_fg(int pgid)
{
	spinlock_acquire(&cons.lk);
	cons.fg_pgid = pgid;
	spinlock_release(&cons.lk);
}

/*
    切换控制台模式 (raw为true进入原始模式, 否则恢复行模式), pid是发起切换的进程
    还没有被读走的输入(提前敲下的字符)保留在缓冲区里, 切换模式不会丢失它们
*/
void cons_set_raw(bool raw, int pid)
{
	spinlock_acquire(&cons.lk);
	cons.raw = raw;
	cons.raw_owner = raw ? pid : 0;
	spinlock_release(&cons.lk);
}

// 进程退出时调用: 如果它让控制台处于原始模式, 恢复行模式, 否则后面的程序将无法正常输入
void cons_proc_exit(int pid)
{
	bool owner;
	spinlock_acquire(&cons.lk);
	owner = cons.raw && cons.raw_owner == pid;
	spinlock_release(&cons.lk);
	if (owner)
		cons_set_raw(false, pid);
}

/*
    带超时地等待控制台输入 (类似Linux的poll/select, 但只针对控制台)
    等到输入缓冲区里有可读的字节, 或者经过了ticks个时钟滴答(1滴答约0.1秒)为止
    返回此时可读的字节数, 超时返回0; ticks为0时只查询不等待
    用途: 区分单独按下的Esc和方向键(ESC [ A)等以ESC开头的转义序列
          读到ESC后等一小会儿, 后续字节紧跟着到来就是转义序列, 否则是单独的Esc
*/
uint32 cons_wait(uint32 ticks)
{
	spinlock_acquire(&cons.lk);
	uint64 deadline = timer_get_ticks() + ticks;
	while (cons.read_idx == cons.writ_idx && timer_get_ticks() < deadline && !proc_signal_pending(myproc())) {
		cons.timed_waiters++;
		proc_sleep_intr(&cons.read_idx, &cons.lk); // 输入到来(cons_edit)或时钟滴答(cons_timer_tick)都会唤醒
		cons.timed_waiters--;
	}
	uint32 n = cons.writ_idx - cons.read_idx;
	spinlock_release(&cons.lk);
	return n;
}

/*
    时钟滴答时由timer_update调用: 叫醒带超时等待的进程, 让它们检查是否已经超时
    持有cons.lk唤醒, 与cons_wait中"检查超时 -> 睡眠"互斥, 不会丢失唤醒
*/
void cons_timer_tick(void)
{
	spinlock_acquire(&cons.lk);
	if (cons.timed_waiters > 0)
		proc_wakeup(&cons.read_idx);
	spinlock_release(&cons.lk);
}
