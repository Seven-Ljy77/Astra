#pragma once

// proc.c: 进程管理相关

void proc_init();          // 进程模块初始化
proc_t *proc_alloc();      // 进程申请
void proc_free(proc_t *p); // 进程释放

pgtbl_t proc_pgtbl_init(uint64 trapframe);          // 页表初始化
void proc_make_first();                             // 创建第一个用户进程
int proc_fork();                                    // 复制子进程
int proc_wait(uint64 addr);                         // 等待子进程退出
void proc_exit(int exit_state);                     // 进程退出
void proc_yield();                                  // 进程放弃CPU
void proc_sleep(void *sleep_space, spinlock_t *lk); // 进程睡眠
void proc_wakeup(void *sleep_space);                // 进程唤醒
void proc_sched();                                  // 进程切换到调度器
void proc_scheduler();                              // 调度器选择合适的进程执行

// sched.c: 调度策略 (多级反馈队列)

void sched_init(void);
void sched_make_runnable(proc_t *p, int reason);    // 进程变为RUNNABLE后加入就绪队列 (持有p->lk)
proc_t *sched_pick(void);                           // 调度器取下一个进程, 没有返回NULL (中断必须关闭)
void sched_cpu_idle(void);                          // 当前核不再运行进程
bool sched_tick(proc_t *p);                         // 时钟滴答记账, 返回true表示p应当让出CPU
bool sched_should_preempt(proc_t *p);               // 有更高级别的进程在等待吗
void sched_set_base_prio(proc_t *p, int level);     // nice
void sched_get_stat(proc_t *p, int *prio, int *base_prio, uint64 *cpu_ticks, uint64 *nsched);
int proc_schedstat(int pid, uint64 user_addr);
int proc_info(int slot, uint64 user_addr);          // 读取进程表第slot个槽位的进程信息
int proc_kill(int pid);
int proc_waitpid(int pid, uint64 user_addr, bool nohang); // 等待指定子进程, 可以不阻塞                             // 标记进程为killed并唤醒它
bool proc_killed(proc_t *p);                        // 进程是否已经被kill      // 读取指定进程(0是自己)的调度统计信息

// exec.c: 重置进程以执行ELF文件

int proc_exec(char *path, char **argv);             // 执行ELF文件, 成功返回argc, 失败返回-1
