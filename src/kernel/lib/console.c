/*
 * 控制台: 在UART之上提供行缓冲的输入输出
 * 来源: 华东师范大学操作系统课程(ECNU-OSLAB-2026)教师提供的lab9框架, 逻辑参考MIT xv6的console.c
 */
#include "mod.h"
#include "../proc/mod.h"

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
			if (uvm_copyin(p->pgtbl, (uint64)tmp, src, cut_len) < 0)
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
	while (read_len < len)
	{
		// 原始模式: 已经读到数据, 缓冲区暂时空了就直接返回, 不等待更多输入
		if (cons.raw && read_len > 0 && cons.read_idx == cons.writ_idx)
			break;
		while (cons.read_idx == cons.writ_idx)
			proc_sleep(&cons.read_idx, &cons.lk);
		
		c = cons.buf[cons.read_idx++ % CONSOLE_INPUT_BUF];

		// Ctrl-D是文件结束符(EOF): 如果这次read已经读到了数据, 把它留给下一次read(那次会返回0)
		if (c == Ctrl('D') && !cons.raw) {
			if (read_len > 0)
				cons.read_idx--;
			break;
		}

		if (is_user_dst) {
			if (uvm_copyout(p->pgtbl, dst, (uint64)&c, 1) < 0)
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

/* 数据输入: UART -> cons.buf */
void cons_edit(int c)
{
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
