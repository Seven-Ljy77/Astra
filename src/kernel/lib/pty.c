/*
 * 来源: 本项目原创，拓展十八（伪终端）。GPL v2。
 * 参考: 语义依据 POSIX 与 Linux 公开文档 pty(7)、termios(3)；代码自行编写。
 */
/*
 * 伪终端 (Astra拓展十八)
 *
 * 一对打开的文件: 主端由"终端程序"(例如code的网页终端)持有, 从端给终端里运行的程序。
 * 写主端相当于敲键盘 (经过console.c的行编辑), 读主端得到屏幕上应当显示的内容 (程序的输出和回显)。
 *
 * 挂断: 主端关闭, 或者会话首进程退出时发生。终端里的进程收到SIGHUP, 之后读终端得到文件结束、写失败,
 * 主端读完剩下的输出后也得到文件结束。忽略SIGHUP的进程可以用TTY_SIGNAL强制结束。
 * 释放: 主端和从端的文件都关闭之后。代数加1, 还把它当作控制终端的进程从此看到的是一个已挂断的终端,
 * 不会读到重新分配给别人的内容。
 */
#include "mod.h"
#include "../proc/mod.h"
#include "../trap/mod.h"
#include "../syscall/type.h"

/* 分配一个伪终端, 成功返回0 */
int pty_alloc(int *idx, uint32 *gen)
{
	for (int i = 1; i < N_TTY; i++) {
		tty_t *t = &tty_table[i];
		spinlock_acquire(&t->lk);
		if (!t->used) {
			t->used = t->master_open = t->slave_open = true;
			t->hung = t->raw = false;
			t->read_idx = t->writ_idx = t->edit_idx = 0;
			t->out_r = t->out_w = 0;
			t->raw_owner = t->fg_pgid = t->leader = 0;
			t->winsize = 24 << 16 | 80;
			*idx = i;
			*gen = t->gen;
			spinlock_release(&t->lk);
			return 0;
		}
		spinlock_release(&t->lk);
	}
	return -1;
}

/* 挂断; 调用时不持有任何锁 */
static void hang_up(int tty, uint32 gen)
{
	tty_t *t = &tty_table[tty];
	spinlock_acquire(&t->lk);
	if (!t->used || tty_dead(t, gen)) {
		spinlock_release(&t->lk);
		return;
	}
	t->hung = true;
	t->fg_pgid = 0;
	proc_wakeup(&t->read_idx);
	proc_wakeup(&t->edit_idx);
	proc_wakeup(&t->out_r);
	proc_wakeup(&t->out_w);
	spinlock_release(&t->lk);
	proc_tty_signal(tty, gen, SIGHUP);
}

/* 主端或从端的文件最后一个引用消失 (file_close) */
void pty_close(int tty, uint32 gen, bool master)
{
	tty_t *t = &tty_table[tty];
	if (master)
		hang_up(tty, gen);
	spinlock_acquire(&t->lk);
	if (master)
		t->master_open = false;
	else
		t->slave_open = false;
	proc_wakeup(&t->out_w); // 从端关闭: 主端读到结束
	if (!t->master_open && !t->slave_open) {
		t->used = false;
		t->gen++;
	}
	spinlock_release(&t->lk);
}

/* 进程退出 (最后一个线程): 它是某个终端的会话首进程时挂断那个终端 */
void tty_session_exit(int pid)
{
	for (int i = 1; i < N_TTY; i++) {
		tty_t *t = &tty_table[i];
		spinlock_acquire(&t->lk);
		bool mine = t->used && t->leader == pid;
		uint32 gen = t->gen;
		spinlock_release(&t->lk);
		if (mine)
			hang_up(i, gen);
	}
}

/* 读主端: 至少读到1个字节才返回; 终端挂断或从端关闭、并且剩下的输出读完时返回0 */
uint32 pty_master_read(int tty, uint32 len, uint64 dst)
{
	tty_t *t = &tty_table[tty];
	char tmp[64];
	uint32 total = 0;

	spinlock_acquire(&t->lk);
	while (t->out_r == t->out_w && t->slave_open && !t->hung) {
		if (proc_signal_pending(myproc())) {
			spinlock_release(&t->lk);
			proc_mark_interrupted();
			return 0;
		}
		proc_sleep_intr(&t->out_w, &t->lk);
	}
	while (total < len && t->out_r != t->out_w) {
		uint32 n = 0;
		while (n < sizeof(tmp) && n < len - total && t->out_r + n != t->out_w) {
			tmp[n] = t->out[(t->out_r + n) % PTY_OUTPUT_BUF];
			n++;
		}
		if (uvm_copyout(myproc()->mm->pgtbl, dst + total, (uint64)tmp, n) < 0)
			break;
		t->out_r += n;
		total += n;
	}
	proc_wakeup(&t->out_r); // 腾出了空间
	spinlock_release(&t->lk);
	return total;
}

/* 这个字节要等读者腾出空间吗 */
static bool must_wait(tty_t *t, int c)
{
	if (t->edit_idx - t->read_idx < t->size)
		return false;
	return t->raw || (t->writ_idx != t->read_idx && c != 3 && c != 26); // Ctrl-C, Ctrl-Z
}

/*
	写主端 (敲键盘), 返回处理了的字节数; 终端已经挂断返回-1
	缓冲区满并且里面有读者可以取走的内容时最多等一个滴答, 仍然没有空间就返回已经写入的数目 (可能是0),
	由调用者决定是否再试, 这样大段粘贴不丢字符。行模式下的Ctrl-C、Ctrl-Z不需要空间, 总能立即处理
*/
uint32 pty_master_write(int tty, uint32 len, uint64 src)
{
	tty_t *t = &tty_table[tty];
	char tmp[64];
	uint32 total = 0, gen;

	spinlock_acquire(&t->lk);
	gen = t->gen;
	if (t->hung || !t->slave_open) {
		spinlock_release(&t->lk);
		return (uint32)-1;
	}
	uint64 deadline = timer_get_ticks() + 1;
	while (total < len && !tty_dead(t, gen)) {
		uint8 next;
		if (uvm_copyin(myproc()->mm->pgtbl, (uint64)&next, src + total, 1) < 0)
			break;
		if (must_wait(t, next)) {
			if (total > 0 || timer_get_ticks() >= deadline || proc_signal_pending(myproc()))
				break;
			t->timed_waiters++;
			proc_sleep_intr(&t->edit_idx, &t->lk);
			t->timed_waiters--;
			continue;
		}
		uint32 n = MIN(len - total, (uint32)sizeof(tmp)), done = 0;
		if (uvm_copyin(myproc()->mm->pgtbl, (uint64)tmp, src + total, n) < 0)
			break;
		int sig = 0;
		while (done < n && sig == 0 && !must_wait(t, (uint8)tmp[done]))
			sig = tty_input(t, (uint8)tmp[done++]);
		total += done;
		if (sig != 0 && t->fg_pgid > 0) {
			int pgid = t->fg_pgid;
			spinlock_release(&t->lk);
			proc_signal(-pgid, sig);
			spinlock_acquire(&t->lk);
		}
	}
	spinlock_release(&t->lk);
	return total;
}

/* sys_ttyctl; master/slave说明fd是伪终端的哪一端 (都为假时是指向控制终端的设备文件) */
int tty_ctl(int tty, uint32 gen, bool master, bool slave, int cmd, uint32 arg)
{
	tty_t *t = &tty_table[tty];
	int pid = myproc()->leader->pid, pgid = 0, ret = -1;

	if (cmd == TTY_SIGNAL) {
		if (!master || (arg != 0 && arg != SIGHUP && arg != SIGKILL))
			return -1;
		if (arg != SIGHUP)
			return proc_tty_signal(tty, gen, (int)arg);
		hang_up(tty, gen);
		return 0;
	}

	spinlock_acquire(&t->lk);
	if (tty != 0 && t->gen != gen) {
		spinlock_release(&t->lk);
		return -1;
	}
	if (cmd == TTY_GWINSZ) {
		ret = (int)t->winsize;
	} else if (cmd == TTY_SWINSZ) {
		if ((arg >> 16) != 0 && (arg >> 16) <= 1000 && (arg & 0xffff) != 0 && (arg & 0xffff) <= 1000) {
			if (t->winsize != arg)
				pgid = t->fg_pgid;
			t->winsize = arg;
			ret = 0;
		}
	} else if (cmd == TTY_SETCTTY) {
		if (slave && !t->hung && t->leader == 0) {
			t->leader = pid;
			ret = 0;
		}
	}
	spinlock_release(&t->lk);

	if (cmd == TTY_SETCTTY && ret == 0)
		proc_set_ctty(tty, gen);
	if (pgid > 0)
		proc_signal(-pgid, SIGWINCH);
	return ret;
}
