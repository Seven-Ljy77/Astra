/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "help.h"
#include "sys.h"

/*
    用户堆空间伸缩
    成功返回new_heap_top, 失败返回-1
*/
uint64 sys_brk(uint64 new_heap_top)
{
	return syscall(SYS_brk, new_heap_top); 
}

/*
    增加一段内存映射
    成功返回映射空间的起始地址, 失败返回-1
*/
uint64 sys_mmap(uint64 start, uint32 len)
{
	return syscall(SYS_mmap, start, len);
}

/*
    解除一段内存映射
    成功返回0 失败返回-1
*/
uint64 sys_munmap(uint64 start, uint32 len)
{
	return syscall(SYS_munmap, start, len);
}

/*
    进程复制
    返回子进程的pid
*/
uint32 sys_fork()
{
	return syscall(SYS_fork);
}

/*
    等待子进程退出
    成功返回子进程的pid, 失败返回-1
*/
uint32 sys_wait(uint32 *exit_state)
{
	return syscall(SYS_wait, exit_state);	
}

/*
	进程退出
	不返回
*/
void sys_exit(uint32 exit_state)
{
	syscall(SYS_exit, exit_state);
}

/*
	让进程睡眠一段时间(每个tick大约0.1秒)
	成功返回0
*/
uint32 sys_sleep(uint32 ntick)
{
	return syscall(SYS_sleep, ntick);
}

/*
	返回当前进程的pid
*/
uint32 sys_getpid()
{
	return syscall(SYS_getpid);
}

/*
    执行ELF文件以替换当前进程的内容
    成功返回argc, 失败返回-1	
*/
uint32 sys_exec(char *path, char **argv)
{
	return syscall(SYS_exec, path, argv);
}

/*
	打开或创建文件
	成功返回fd, 失败返回-1
*/
uint32 sys_open(char *path, uint32 open_mode)
{
	return syscall(SYS_open, path, open_mode);
}

/*
	关闭文件
	成功返回0, 失败返回-1
*/
uint32 sys_close(uint32 fd)
{
	return syscall(SYS_close, fd);
}

/*
	读取文件内容
	成功返回读到的字节数, 失败返回0
*/
uint32 sys_read(uint32 fd, uint32 len, void *addr)
{
	return syscall(SYS_read, fd, len, addr);
}

/*
	写入文件内容
	成功返回写入的字节数, 失败返回0
*/
uint32 sys_write(uint32 fd, uint32 len, void *addr)
{
	return syscall(SYS_write, fd, len, addr);
}

/*
	调整读写指针的位置
	成功返回新的偏移量, 失败返回-1
*/
uint32 sys_lseek(uint32 fd, uint32 offset, uint32 flag)
{
	return syscall(SYS_lseek, fd, offset, flag);
}

/*
    复制文件控制权
    成功返回new_fd, 失败返回-1
*/
uint32 sys_dup(uint32 fd)
{
	return syscall(SYS_dup, fd);
}

/*
	获取文件信息
	成功返回0, 失败返回-1
*/
uint32 sys_fstat(uint32 fd, file_stat_t *stat)
{
	return syscall(SYS_fstat, fd, stat);
}

/*
	获取目录中的所有目录项信息
	成功返回读到的字节数, 失败返回-1
*/
uint32 sys_get_dentries(uint32 fd, dentry_t *buf, uint32 buf_len)
{
	return syscall(SYS_get_dentries, fd, buf, buf_len);
}

/*
	创建一个目录
	成功返回0, 失败返回-1
*/
uint32 sys_mkdir(char *path)
{
	return syscall(SYS_mkdir, path);
}

/*
	修改当前工作目录
	成功返回0, 失败返回-1
*/
uint32 sys_chdir(char *new_path)
{
	return syscall(SYS_chdir, new_path);
}

/*
	打印当前工作目录的绝对路径
*/
uint32 sys_print_cwd()
{
	return syscall(SYS_print_cwd);
}

/*
	新建硬链接
	成功返回0, 失败返回-1
*/
uint32 sys_link(char *old_path, char *new_path)
{
	return syscall(SYS_link, old_path, new_path);
}

/*
	解除硬链接
	成功返回0, 失败返回-1
*/
uint32 sys_unlink(char *path)
{
	return syscall(SYS_unlink, path);
}

uint32 sys_rename(char *old_path, char *new_path)
{
	return syscall(SYS_rename, old_path, new_path);
}

uint32 sys_panictest(uint32 n)
{
	return syscall(SYS_panictest, n);
}

/*
	获取内存统计信息 (空闲页数、写时复制/懒分配缺页次数)
	成功返回0, 失败返回-1
*/
uint32 sys_memstat(memstat_t *st)
{
	return syscall(SYS_memstat, st);
}

/*
	创建管道: fds[0]是读端, fds[1]是写端
	成功返回0, 失败返回-1
*/
uint32 sys_pipe(uint32 fds[2])
{
	return syscall(SYS_pipe, fds);
}

/*
	复制文件描述符到指定编号 (如果new_fd已经打开则先关闭)
	成功返回new_fd, 失败返回-1
*/
uint32 sys_dup2(uint32 old_fd, uint32 new_fd)
{
	return syscall(SYS_dup2, old_fd, new_fd);
}

/*
	获取当前工作目录的绝对路径
	成功返回路径长度, 失败返回-1
*/
int sys_getcwd(char *buf, uint32 len)
{
	return syscall(SYS_getcwd, buf, len);
}

/*
	切换控制台模式: raw=1 原始模式 (内核不做行编辑和回显), raw=0 行模式
*/
uint32 sys_consmode(uint32 raw)
{
	return syscall(SYS_consmode, raw);
}

/*
	读取进程的调度统计信息 (pid为0表示自己)
	成功返回0, 失败返回-1
*/
uint32 sys_schedstat(uint32 pid, schedstat_t *st)
{
	return syscall(SYS_schedstat, pid, st);
}

/*
	设置基础优先级: 0最高, 3最低 (多级反馈队列共4级); 之后fork出的子进程继承
	成功返回0, 失败返回-1
*/
uint32 sys_nice(uint32 level)
{
	return syscall(SYS_nice, level);
}

/*
	带超时地等待控制台输入: 最多等ticks个时钟滴答(1滴答约0.1秒), 0表示只查询
	返回可读的字节数, 超时返回0
*/
uint32 sys_cons_wait(uint32 ticks)
{
	return syscall(SYS_cons_wait, ticks);
}

/* 获取系统信息, 成功返回0 */
uint32 sys_uname(utsname_t *u)
{
	return syscall(SYS_uname, u);
}

/* 读取进程表第slot个槽位的进程信息 (空闲槽位pid为0), slot越界返回-1 */
uint32 sys_procinfo(uint32 slot, procinfo_t *info)
{
	return syscall(SYS_procinfo, slot, info);
}

/* 获取文件系统容量信息, 成功返回0 */
uint32 sys_statfs(statfs_t *st)
{
	return syscall(SYS_statfs, st);
}

/* 向进程pid (pid<0时是进程组-pid) 发送信号sig, 成功返回0 */
int sys_kill(int pid, int sig)
{
	return (int)syscall(SYS_kill, pid, sig);
}

/* 开机以来的时钟滴答数 (1滴答约0.1秒) */
uint64 sys_uptime()
{
	return syscall(SYS_uptime);
}

/*
	等待子进程退出: pid为-1时等待任意子进程; options为WAIT_NOHANG时不阻塞
	返回子进程pid; 不阻塞且子进程都还没退出时返回0; 没有符合条件的子进程返回-1
*/
int sys_waitpid(int pid, uint32 *exit_state, uint32 options)
{
	return (int)syscall(SYS_waitpid, pid, exit_state, options);
}

/*
	信号处理函数返回后跳到这里 (内核把处理函数的ra设成它的地址)
	此时sp正好指向内核压在用户栈上的sigframe, 内核从sp取回被打断时的现场
	不能写成C函数: 函数序言会移动sp; 所以用两条汇编指令直接发起sigreturn, 它不会返回
*/
#define __STR(x) #x
#define STR(x) __STR(x)
__asm__(
	".text\n"
	".globl __sigreturn\n"
	"__sigreturn:\n"
	"	li a7, " STR(SYS_sigreturn) "\n"
	"	ecall\n");
void __sigreturn(void);

/*
	设置信号sig的处理方式: SIG_DFL / SIG_IGN / 处理函数 (参数是信号号)
	返回原来的处理方式, 失败(SIGKILL或非法信号)返回SIG_ERR
*/
sighandler_t signal(int sig, sighandler_t handler)
{
	return (sighandler_t)syscall(SYS_signal, sig, handler, __sigreturn);
}

/* 设置进程组: pid为0表示自己, pgid为0表示以pid为组号; 成功返回0 */
int sys_setpgid(int pid, int pgid)
{
	return (int)syscall(SYS_setpgid, pid, pgid);
}

/* 设置控制台的前台进程组 (Ctrl-C发给它); 成功返回0 */
int sys_tcsetpgrp(int pgid)
{
	return (int)syscall(SYS_tcsetpgrp, pgid);
}

uint32 sys_sync()
{
	return syscall(SYS_sync);
}

uint32 sys_fsstat(fsstat_t *st)
{
	return syscall(SYS_fsstat, st);
}

int sys_crash(uint32 nwrites)
{
	return syscall(SYS_crash, nwrites);
}

/* 线程 (Astra拓展十二): 一般通过thread.c中的thread_create / thread_join使用 */
int sys_clone(void *entry, void *arg, void *stack)
{
	return (int)syscall(SYS_clone, entry, arg, stack);
}

void sys_thread_exit(int code)
{
	syscall(SYS_thread_exit, code);
}

int sys_thread_join(int tid, int *code)
{
	return (int)syscall(SYS_thread_join, tid, code);
}

int sys_gettid(void)
{
	return (int)syscall(SYS_gettid);
}

int sys_futex(volatile int *addr, int op, int val)
{
	return (int)syscall(SYS_futex, addr, op, val);
}

/* 网络 (Astra拓展十五) */
int sys_socket(uint32 type)
{
	return (int)syscall(SYS_socket, type);
}

int sys_sendto(int fd, void *buf, uint32 len, netaddr_t *to)
{
	return (int)syscall(SYS_sendto, fd, buf, len, to);
}

int sys_recvfrom(int fd, void *buf, uint32 len, netaddr_t *from, uint32 timeout)
{
	return (int)syscall(SYS_recvfrom, fd, buf, len, from, timeout);
}

int sys_bind(int fd, uint32 port)
{
	return (int)syscall(SYS_bind, fd, port);
}

int sys_connect(int fd, netaddr_t *to, uint32 timeout)
{
	return (int)syscall(SYS_connect, fd, to, timeout);
}

int sys_listen(int fd, uint32 backlog)
{
	return (int)syscall(SYS_listen, fd, backlog);
}

int sys_accept(int fd, netaddr_t *from, uint32 timeout)
{
	return (int)syscall(SYS_accept, fd, from, timeout);
}

int sys_shutdown(int fd)
{
	return (int)syscall(SYS_shutdown, fd);
}

int sys_openpty(uint32 fds[2])
{
	return (int)syscall(SYS_openpty, fds);
}

int sys_ttyctl(int fd, int cmd, uint32 arg)
{
	return (int)syscall(SYS_ttyctl, fd, cmd, arg);
}

int sys_netinfo(netinfo_t *info)
{
	return (int)syscall(SYS_netinfo, info);
}
