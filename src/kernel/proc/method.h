/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab4 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once

// proc.c: 进程管理相关

void proc_init();          // 进程模块初始化
inode_t *proc_cwd_get(void);        // 工作目录的一个引用 (用完inode_put)
void files_get(files_t *f);          // 打开文件表引用数+1 (创建线程)
void files_put(files_t *f);          // 引用数-1, 最后一个使用者关闭全部文件
void group_wakeup(proc_t *leader, void *chan); // 叫醒线程组中睡在chan上的线程 (持有leader->lk)
void group_kill_others(proc_t *p);   // 组里其他线程收到SIGKILL
void thread_finish(proc_t *p, int code); // 当前线程离开; 最后一个线程让进程成为僵尸
int thread_exec_prepare(void);       // exec之前结束其他线程

// 浮点现场 (proc.c, 寄存器的存取在fpu.S)
void fpu_save(proc_t *p);                    // 让p->fpu与寄存器一致 (没有修改过就不存)
void fpu_restore(proc_t *p);                 // 返回用户态之前: 需要时从p->fpu装入寄存器 (中断必须关闭)
void fpu_reset(proc_t *p);                   // 全部清零 (exec)

// thread.c: 线程 (Astra拓展十二)
int proc_clone(uint64 entry, uint64 arg, uint64 stack); // 创建线程, 返回tid
void proc_thread_exit(int code);                        // 结束当前线程
int proc_thread_join(int tid, uint64 user_addr);        // 等待并回收同组线程
void futex_init(void);
int futex_wait(uint64 addr, uint32 val);                // *addr == val 时睡眠
int futex_wake(uint64 addr, int n);                     // 唤醒最多n个等待者
proc_t *proc_alloc(mm_t *share_mm); // 进程申请 (share_mm非NULL时共用地址空间)
void proc_free(proc_t *p); // 进程释放

void proc_make_first();                             // 创建第一个用户进程
int proc_fork();                                    // 复制子进程
int proc_wait(uint64 addr);                         // 等待子进程退出
void proc_exit(int exit_state);                     // 进程退出
void proc_yield();                                  // 进程放弃CPU
void proc_sleep(void *sleep_space, spinlock_t *lk); // 进程睡眠 (不可被信号打断)
void proc_sleep_intr(void *sleep_space, spinlock_t *lk); // 可被信号打断的睡眠: 已经有信号要处理时不睡
void proc_wakeup(void *sleep_space);                // 进程唤醒
void proc_sched();                                  // 进程切换到调度器
void proc_scheduler();                              // 调度器选择合适的进程执行

// sched.c: 调度策略 (多级反馈队列)

void sched_init(void);
void sched_make_runnable(proc_t *p, int reason);    // 进程变为RUNNABLE后加入就绪队列 (持有p->lk)
proc_t *sched_pick(void);                           // 调度器取下一个进程, 没有返回NULL (中断必须关闭)
void sched_cpu_idle(void);                          // 当前核不再运行进程
void sched_run_begin(proc_t *p);                    // p开始在本核上运行 (持有p->lk)
void sched_run_end(proc_t *p);                      // p离开CPU, 扣除这次实际运行的时间 (持有p->lk)
bool sched_tick(proc_t *p);                         // 时钟滴答记账, 返回true表示p应当让出CPU
bool sched_should_preempt(proc_t *p);               // 有更高级别的进程在等待吗
void sched_set_base_prio(proc_t *p, int level);     // nice
void sched_get_stat(proc_t *p, int *prio, int *base_prio, uint64 *cpu_ticks, uint64 *nsched);
int proc_schedstat(int pid, uint64 user_addr);     // 读取指定进程(0是自己)的调度统计信息
int proc_info(int slot, uint64 user_addr);          // 读取进程表第slot个槽位的进程信息
int proc_waitpid(int pid, uint64 user_addr, bool nohang, bool untraced); // 等待指定子进程, 可以不阻塞; untraced: 也报告被停止的子进程
void proc_stop(int sig);                            // 当前进程停止, 直到SIGCONT/SIGKILL (作业控制)

// signal.c: 信号与进程组 (Astra拓展)

int proc_signal(int pid, int sig);                  // 发送信号: pid>0单个进程, pid<0进程组-pid
bool proc_signal_pending(proc_t *p);                // 有需要立即处理的信号吗 (可中断的等待循环检查它)
void proc_set_ctty(int tty, uint32 gen);             // 设置本进程的控制终端
int proc_tty_signal(int tty, uint32 gen, int sig);   // 给一个终端里的所有进程发信号
void proc_mark_interrupted(void);                   // 可中断的等待因为信号而放弃、还没有做任何事: 允许重新执行系统调用
void signal_send_locked(proc_t *p, int sig);         // 发送信号 (调用者持有p->lk)
void signal_deliver(void);                          // 返回用户态之前投递一个信号 (trap_user_return调用)
int64 signal_set_handler(int sig, uint64 handler, uint64 restorer); // 设置处理方式, 返回原来的
uint64 signal_return(void);                         // sigreturn: 从用户栈恢复现场
void signal_fork(proc_t *parent, proc_t *child);    // fork时继承 (持有child->lk)
void signal_exec(proc_t *p);                        // exec成功后重置用户处理函数
int proc_setpgid(int pid, int pgid);                // 设置进程组

// exec.c: 重置进程以执行ELF文件

int proc_exec(char *path, char **argv);             // 执行ELF文件, 成功返回argc, 失败返回-1
