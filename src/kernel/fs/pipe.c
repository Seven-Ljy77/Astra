/*
 * 来源: 本项目原创，拓展二（管道）。GPL v2。
 * 参考: 环形缓冲区与睡眠/唤醒的思路与 MIT xv6 的 pipe 相似，代码自行编写。
 */
/*
 * 管道: 进程之间的单向字节流 (Astra拓展)
 *
 * 一个管道由一块内核页面构成的环形缓冲区和两个file(读端、写端)组成, 它们以file_t的形式
 * 出现在进程的打开文件表里, 所以read/write/close/dup/dup2/fork继承都不需要特殊处理。
 * 读写双方通过睡眠/唤醒同步:
 *   - 缓冲区空且写端还开着: 读者睡眠; 缓冲区空且写端已全部关闭: 读到EOF(返回0)
 *   - 缓冲区满且读端还开着: 写者睡眠; 读端已全部关闭: 写入失败(没有人会读, 避免永远阻塞)
 */
#include "mod.h"
#include "../proc/mod.h"

_Static_assert(sizeof(pipe_t) <= PGSIZE, "pipe_t must fit in one page");

static void pipe_copy_in(pipe_t *pp, uint8 *tmp, uint32 n)
{
	for (uint32 i = 0; i < n; i++)
		pp->data[pp->nwrite++ % PIPE_SIZE] = tmp[i];
}

/* 创建管道: 成功返回0, *rf是读端, *wf是写端; 资源不足返回-1 */
int pipe_alloc(file_t **rf, file_t **wf)
{
	pipe_t *pp = pmem_alloc_reserve(true, 64); /* 管道页面是内核页, 留一些余量给页表等必须成功的分配 */
	if (pp == NULL)
		return -1;

	*rf = file_alloc();
	*wf = file_alloc();
	if (*rf == NULL || *wf == NULL) {
		if (*rf != NULL) { (*rf)->ref = 0; }
		if (*wf != NULL) { (*wf)->ref = 0; }
		pmem_free((uint64)pp, true);
		return -1;
	}

	spinlock_init(&pp->lk, "pipe");
	pp->nread = 0;
	pp->nwrite = 0;
	pp->read_open = true;
	pp->write_open = true;

	(*rf)->type = FILE_TYPE_PIPE;
	(*rf)->pipe = pp;
	(*rf)->readable = true;
	(*rf)->writbale = false;
	(*wf)->type = FILE_TYPE_PIPE;
	(*wf)->pipe = pp;
	(*wf)->readable = false;
	(*wf)->writbale = true;
	return 0;
}

/* 关闭管道的一端 (由file_close在最后一个引用消失时调用) */
void pipe_close(pipe_t *pp, bool is_write_end)
{
	spinlock_acquire(&pp->lk);
	if (is_write_end) {
		pp->write_open = false;
		proc_wakeup(&pp->nread);  /* 读者会读到EOF */
	} else {
		pp->read_open = false;
		proc_wakeup(&pp->nwrite); /* 写者会发现没有读者 */
	}
	bool both_closed = !pp->read_open && !pp->write_open;
	spinlock_release(&pp->lk);

	if (both_closed)
		pmem_free((uint64)pp, true);
}

/* 从管道读取: 至少读到1个字节才返回; 写端全部关闭且数据读完返回0 (EOF) */
uint32 pipe_read(pipe_t *pp, uint32 len, uint64 dst, bool is_user_dst)
{
	uint8 tmp[64];
	uint32 total = 0;

	spinlock_acquire(&pp->lk);
	while (pp->nread == pp->nwrite && pp->write_open) {
		if (proc_signal_pending(myproc())) { /* 有信号要处理 (例如被kill、Ctrl-C): 不再等待 */
			spinlock_release(&pp->lk);
			proc_mark_interrupted();
			return 0;
		}
		proc_sleep_intr(&pp->nread, &pp->lk);
	}

	while (total < len && pp->nread != pp->nwrite) {
		/* 先从环形缓冲区取一小段到tmp, 再拷贝给读者 */
		uint32 n = 0;
		while (n < sizeof(tmp) && n < len - total && pp->nread + n != pp->nwrite) {
			tmp[n] = pp->data[(pp->nread + n) % PIPE_SIZE];
			n++;
		}
		if (is_user_dst) {
			if (uvm_copyout(myproc()->mm->pgtbl, dst + total, (uint64)tmp, n) < 0)
				break;
		} else
			memmove((void *)(dst + total), tmp, n);
		pp->nread += n;
		total += n;
	}
	proc_wakeup(&pp->nwrite); /* 腾出了空间 */
	spinlock_release(&pp->lk);
	return total;
}

/* 向管道写入: 全部写完才返回; 读端全部关闭则返回已经写入的字节数 */
uint32 pipe_write(pipe_t *pp, uint32 len, uint64 src, bool is_user_src)
{
	uint8 tmp[64];
	uint32 total = 0;

	spinlock_acquire(&pp->lk);
	while (total < len) {
		if (!pp->read_open)
			break;
		if (proc_signal_pending(myproc())) {
			if (total == 0)
				proc_mark_interrupted();
			break;
		}
		if (pp->nwrite - pp->nread == PIPE_SIZE) { /* 满了: 叫醒读者, 自己睡眠 */
			proc_wakeup(&pp->nread);
			proc_sleep_intr(&pp->nwrite, &pp->lk);
			continue;
		}

		uint32 n = MIN(MIN(len - total, (uint32)sizeof(tmp)), PIPE_SIZE - (pp->nwrite - pp->nread));
		if (is_user_src) {
			if (uvm_copyin(myproc()->mm->pgtbl, (uint64)tmp, src + total, n) < 0)
				break;
		} else
			memmove(tmp, (void *)(src + total), n);
		pipe_copy_in(pp, tmp, n);
		total += n;
	}
	proc_wakeup(&pp->nread);
	spinlock_release(&pp->lk);
	return total;
}
