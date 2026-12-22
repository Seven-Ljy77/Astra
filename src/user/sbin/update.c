/*
 * 来源: 本项目原创，拓展九（文件系统日志）。GPL v2。
 * 参考: 沿用早期 Unix /etc/update 的做法。
 */
/*
 * update: 定期把文件系统的修改提交到磁盘 (Astra 拓展九)
 *
 * 内核的日志会把多个操作合并进一个事务、延迟提交 (见 src/kernel/fs/log.c);
 * 只要还有文件系统操作, 事务最多延迟 0.5 秒就会提交。但系统空闲时没有新的操作,
 * 最后一个事务就会一直留在内存里。update 每 0.5 秒调用一次 sync 解决这个问题 ——
 * 早期 Unix 的 /etc/update 也是这样每隔一段时间调用 sync 的。
 * 由 1 号进程在启动时创建; 事务为空时 sync 不写盘。
 */
#include "help.h"

void main(int argc, char *argv[])
{
	while (1) {
		sys_sync();
		sys_sleep(5);
	}
}
