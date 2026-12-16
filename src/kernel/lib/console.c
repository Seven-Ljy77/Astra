/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/*
 * 控制台: 在UART之上提供行缓冲的输入输出
 * Astra拓展十八: 行编辑、回显等状态改为每个终端一份(tty_t), 串口控制台是tty_table[0], 伪终端见pty.c
 * 加锁顺序: tty的锁 -> 进程锁、时钟锁; 发信号在释放tty的锁之后
 * 来源: 华东师范大学操作系统课程(ECNU-OSLAB-2026)教师提供的lab9框架, 逻辑参考MIT xv6的console.c
 */
#include "mod.h"
#include "../proc/mod.h"
#include "../trap/mod.h"

#define BACKSPACE 0x100
#define Ctrl(x) ((x)-'@')

tty_t tty_table[N_TTY];
#define cons tty_table[0]

static char cons_buf[CONSOLE_INPUT_BUF];
static char pty_in[N_PTY][PTY_INPUT_BUF], pty_out[N_PTY][PTY_OUTPUT_BUF];

void cons_init()
{
	for (int i = 0; i < N_TTY; i++) {
		tty_t *t = &tty_table[i];
		spinlock_init(&t->lk, i == 0 ? "console" : "pty");
		t->buf = i == 0 ? cons_buf : pty_in[i - 1];
		t->out = i == 0 ? NULL : pty_out[i - 1];
		t->size = i == 0 ? CONSOLE_INPUT_BUF : PTY_INPUT_BUF;
		t->winsize = 24 << 16 | 80;
	}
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

/* 回显: 串口直接发送; 伪终端放进输出缓冲区, 放不下就丢掉 (调用者可能不能睡眠) */
static void tty_echo(tty_t *t, int c)
{
	if (t == &cons) {
		cons_putc(c);
		return;
	}
	char s[3] = {(char)c, ' ', '\b'};
	uint32 n = 1;
	if (c == BACKSPACE) {
		s[0] = '\b';
		n = 3;
	}
	if (PTY_OUTPUT_BUF - (t->out_w - t->out_r) < n)
		return;
	for (uint32 i = 0; i < n; i++)
		t->out[t->out_w++ % PTY_OUTPUT_BUF] = s[i];
	proc_wakeup(&t->out_w);
}

/* 调用者的控制终端 */
int tty_current(uint32 *gen)
{
	proc_t *p = myproc();
	*gen = p == NULL ? 0 : p->ctty_gen;
	return p == NULL ? 0 : p->ctty;
}

bool tty_dead(tty_t *t, uint32 gen)
{
	return t != &cons && (t->gen != gen || t->hung);
}

/*
	数据输出: src -> 终端
	串口直接发送; 伪终端写进输出缓冲区, 满了就等主端读走, 终端已经挂断时返回已经写入的字节数
*/
uint32 tty_write(int tty, uint32 gen, uint32 len, uint64 src, bool is_user_src)
{
	tty_t *t = &tty_table[tty];
	char tmp[64];
	uint32 write_len = 0, cut_len;
	proc_t *p = myproc();

	spinlock_acquire(&t->lk);
	while (write_len < len && !tty_dead(t, gen))
	{
		cut_len = MIN(len-write_len, sizeof(tmp));
		if (t != &cons) {
			uint32 room = PTY_OUTPUT_BUF - (t->out_w - t->out_r);
			if (room == 0) {
				if (proc_signal_pending(p)) {
					if (write_len == 0)
						proc_mark_interrupted();
					break;
				}
				proc_sleep_intr(&t->out_r, &t->lk);
				continue;
			}
			cut_len = MIN(cut_len, room);
		}
		if (is_user_src) {
			if (uvm_copyin(p->mm->pgtbl, (uint64)tmp, src, cut_len) < 0)
				break; // 用户地址非法: 只输出已经成功拷贝的部分
		} else
			memmove(tmp, (void*)src, cut_len);

		for (uint32 i = 0; i < cut_len; i++) {
			if (t == &cons)
				cons_putc(tmp[i]);
			else
				t->out[t->out_w++ % PTY_OUTPUT_BUF] = tmp[i];
		}
		if (t != &cons)
			proc_wakeup(&t->out_w);
		
		src += cut_len;
		write_len += cut_len;
	}
	spinlock_release(&t->lk);

	return write_len;
}

/* 数据读取: 终端的输入缓冲区 -> dst; 终端挂断后返回0 */
uint32 tty_read(int tty, uint32 gen, uint32 len, uint64 dst, bool is_user_dst)
{
	tty_t *t = &tty_table[tty];
	uint32 read_len = 0, cur_gen;
	proc_t *p = myproc();
	bool own = p != NULL && tty_current(&cur_gen) == tty && cur_gen == gen; // 读的是自己的控制终端
	char c;

	spinlock_acquire(&t->lk);
	/*
		作业控制 (Astra拓展十一): 设置了前台进程组时, 不在前台的进程读终端会和前台抢键盘输入,
		给它的进程组发送SIGTTIN (默认动作是停止), 等shell用fg把它放到前台、继续运行后重新读
		忽略SIGTTIN的进程 (例如shell自己) 照常读: 否则它会把"读到0个字节"当成文件结束
		(sig_handler只由进程自己修改, 这里读自己的不需要加锁)
	*/
	if (own && !tty_dead(t, gen) && t->fg_pgid != 0 && p->pgid != t->fg_pgid && p->sig_handler[SIGTTIN] != SIG_IGN) {
		int pgid = p->pgid;
		spinlock_release(&t->lk);
		proc_signal(-pgid, SIGTTIN);
		proc_mark_interrupted();
		return 0;
	}
	while (read_len < len && !tty_dead(t, gen))
	{
		// 原始模式: 已经读到数据, 缓冲区暂时空了就直接返回, 不等待更多输入
		if (t->raw && read_len > 0 && t->read_idx == t->writ_idx)
			break;
		while (t->read_idx == t->writ_idx && !tty_dead(t, gen)) {
			if (p != NULL && proc_signal_pending(p)) { // 有信号要处理 (例如Ctrl-C): 返回已经读到的部分
				spinlock_release(&t->lk);
				if (read_len == 0)
					proc_mark_interrupted(); // 例如Ctrl-Z: 继续运行后重新读
				return read_len;
			}
			proc_sleep_intr(&t->read_idx, &t->lk);
		}
		if (tty_dead(t, gen))
			break;
		
		c = t->buf[t->read_idx++ % t->size];

		// Ctrl-D是文件结束符(EOF): 如果这次read已经读到了数据, 把它留给下一次read(那次会返回0)
		if (c == Ctrl('D') && !t->raw) {
			if (read_len > 0)
				t->read_idx--;
			break;
		}

		if (is_user_dst) {
			if (uvm_copyout(p->mm->pgtbl, dst, (uint64)&c, 1) < 0)
				break; // 用户地址非法: 返回已经读到的部分
		} else
			memmove((void*)dst, &c, 1);
		
		dst++;
		read_len++;

		if (c == '\n' && !t->raw)
			break;
	}
	if (t != &cons)
		proc_wakeup(&t->edit_idx); // 腾出了空间: 主端可能在等
	spinlock_release(&t->lk);

	return read_len;
}

uint32 cons_write(uint32 len, uint64 src, bool is_user_src)
{
	uint32 gen;
	int tty = tty_current(&gen);
	return tty_write(tty, gen, len, src, is_user_src);
}

uint32 cons_read(uint32 len, uint64 dst, bool is_user_dst)
{
	uint32 gen;
	int tty = tty_current(&gen);
	return tty_read(tty, gen, len, dst, is_user_dst);
}

/*
    数据输入: UART或伪终端主端 -> 输入缓冲区 (调用者持有t->lk)
    行模式下的Ctrl-C (Astra拓展): 不放进缓冲区, 丢弃正在编辑的这一行, 回显^C,
    并向前台进程组发送SIGINT。原始模式下Ctrl-C和其他字节一样交给程序 (shell读命令行、vim自己处理)
    Ctrl-Z (作业控制, Astra拓展十一) 与Ctrl-C相同, 发送的是SIGTSTP
    返回要发给前台进程组的信号 (0表示没有), 由调用者释放锁之后发送:
    发送要拿进程锁, 而进程退出时会在持有自己的锁之外调用cons_proc_exit, 避免锁序问题
*/
int tty_input(tty_t *t, int c)
{
	if (t->raw) {
		// 原始模式: 不回显、不编辑 ('\r'仍然转换成'\n'), 字节直接交给读者, 由用户程序自己处理
		if (c != 0 && t->edit_idx - t->read_idx < t->size) {
			t->buf[t->edit_idx++ % t->size] = (c == '\r') ? '\n' : c;
			t->writ_idx = t->edit_idx;
			proc_wakeup(&t->read_idx);
		}
		return 0;
	}

	switch (c)
	{
	case Ctrl('C'): // 中断前台进程组
	case Ctrl('Z'): // 停止前台进程组
		t->edit_idx = t->writ_idx; // 还没有提交的半行作废
		tty_echo(t, '^');
		tty_echo(t, c == Ctrl('C') ? 'C' : 'Z');
		tty_echo(t, '\n');
		return c == Ctrl('C') ? SIGINT : SIGTSTP;

	case Ctrl('U'): // 删除当前行
		while (t->edit_idx != t->writ_idx &&
			t->buf[(t->edit_idx - 1) % t->size] != '\n')
		{
			t->edit_idx--;
			tty_echo(t, BACKSPACE);
		}
		break;
	
	case Ctrl('H'): // 处理Backspace
	case '\x7f':
		if (t->edit_idx != t->writ_idx) {
			t->edit_idx--;
			tty_echo(t, BACKSPACE);
		}
		break;

	default:
		if (c != 0 && t->edit_idx - t->read_idx < t->size) {
			if (c == '\r')
				c = '\n';
			
			if (c != Ctrl('D')) // EOF标记不回显
				tty_echo(t, c);

			t->buf[t->edit_idx++ % t->size] = c;

			// 唤醒读者的情况: 读到行尾 / 缓冲区已满
			if (c == '\n' || c == Ctrl('D') || t->edit_idx == t->read_idx + t->size) {
				t->writ_idx = t->edit_idx;
				proc_wakeup(&t->read_idx);
			}
		}
		break;
	}
	return 0;
}

/* 串口收到一个字节 (uart_intr) */
void cons_edit(int c)
{
	spinlock_acquire(&cons.lk);
	int sig = tty_input(&cons, c);
	int pgid = cons.fg_pgid;
	spinlock_release(&cons.lk);

	if (sig != 0 && pgid > 0)
		proc_signal(-pgid, sig);
}

/* 设置前台进程组 (sys_tcsetpgrp); pgid为0表示没有前台进程组, Ctrl-C不发给任何进程 */
void cons_set_fg(int pgid)
{
	uint32 gen;
	tty_t *t = &tty_table[tty_current(&gen)];
	spinlock_acquire(&t->lk);
	if (!tty_dead(t, gen))
		t->fg_pgid = pgid;
	spinlock_release(&t->lk);
}

/*
    切换终端模式 (raw为true进入原始模式, 否则恢复行模式), pid是发起切换的进程
    还没有被读走的输入(提前敲下的字符)保留在缓冲区里, 切换模式不会丢失它们
*/
void cons_set_raw(bool raw, int pid)
{
	uint32 gen;
	tty_t *t = &tty_table[tty_current(&gen)];
	spinlock_acquire(&t->lk);
	if (!tty_dead(t, gen)) {
		t->raw = raw;
		t->raw_owner = raw ? pid : 0;
	}
	spinlock_release(&t->lk);
}

// 进程退出时调用: 如果它让某个终端处于原始模式, 恢复行模式, 否则后面的程序将无法正常输入
void cons_proc_exit(int pid)
{
	for (int i = 0; i < N_TTY; i++) {
		tty_t *t = &tty_table[i];
		spinlock_acquire(&t->lk);
		if (t->raw && t->raw_owner == pid) {
			t->raw = false;
			t->raw_owner = 0;
		}
		spinlock_release(&t->lk);
	}
}

/*
    带超时地等待终端输入 (类似Linux的poll/select, 但只针对控制终端)
    等到输入缓冲区里有可读的字节, 或者经过了ticks个时钟滴答(1滴答约0.1秒)为止
    返回此时可读的字节数, 超时返回0; ticks为0时只查询不等待
    用途: 区分单独按下的Esc和方向键(ESC [ A)等以ESC开头的转义序列
          读到ESC后等一小会儿, 后续字节紧跟着到来就是转义序列, 否则是单独的Esc
*/
uint32 cons_wait(uint32 ticks)
{
	uint32 gen;
	tty_t *t = &tty_table[tty_current(&gen)];
	spinlock_acquire(&t->lk);
	uint64 deadline = timer_get_ticks() + ticks;
	while (!tty_dead(t, gen) && t->read_idx == t->writ_idx && timer_get_ticks() < deadline && !proc_signal_pending(myproc())) {
		t->timed_waiters++;
		proc_sleep_intr(&t->read_idx, &t->lk); // 输入到来(tty_input)或时钟滴答(cons_timer_tick)都会唤醒
		t->timed_waiters--;
	}
	uint32 n = tty_dead(t, gen) ? 0 : t->writ_idx - t->read_idx;
	spinlock_release(&t->lk);
	return n;
}

/*
    时钟滴答时由timer_update调用: 叫醒带超时等待的进程, 让它们检查是否已经超时
    持有终端的锁唤醒, 与等待方的"检查超时 -> 睡眠"互斥, 不会丢失唤醒
*/
void cons_timer_tick(void)
{
	for (int i = 0; i < N_TTY; i++) {
		tty_t *t = &tty_table[i];
		spinlock_acquire(&t->lk);
		if (t->timed_waiters > 0) {
			proc_wakeup(&t->read_idx);
			proc_wakeup(&t->edit_idx);
		}
		spinlock_release(&t->lk);
	}
}
