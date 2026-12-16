/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#pragma once

typedef struct file file_t;

void syscall(void);

void arg_uint32(int n, uint32 *ip);
void arg_uint64(int n, uint64 *ip);
int arg_str(int n, char *buf, int maxlen);
int arg_fd(int n, uint32 *pfd, file_t **pfile);

uint64 sys_brk();
uint64 sys_mmap();
uint64 sys_munmap();

uint64 sys_fork();
uint64 sys_wait();
uint64 sys_exit();
uint64 sys_sleep();
uint64 sys_getpid();
uint64 sys_exec();
// Lab9 新增: 文件管理
uint64 sys_open();
uint64 sys_close();
uint64 sys_read();
uint64 sys_write();
uint64 sys_lseek();
uint64 sys_dup();
uint64 sys_fstat();
uint64 sys_get_dentries();
uint64 sys_mkdir();
uint64 sys_chdir();
uint64 sys_print_cwd();
uint64 sys_link();
uint64 sys_unlink();
uint64 sys_rename();
uint64 sys_panictest();
// Lab7 新增: 磁盘管理
uint64 sys_alloc_block();
uint64 sys_free_block();
uint64 sys_alloc_inode();
uint64 sys_free_inode();
uint64 sys_show_bitmap();
uint64 sys_get_block();
uint64 sys_put_block();
uint64 sys_read_block();
uint64 sys_write_block();
uint64 sys_show_buffer();
uint64 sys_flush_buffer();
uint64 sys_print_str();
// 拓展: 内存统计、管道
uint64 sys_memstat();
uint64 sys_pipe();
uint64 sys_dup2();
uint64 sys_getcwd();
uint64 sys_consmode();
uint64 sys_schedstat();
uint64 sys_nice();
uint64 sys_cons_wait();
uint64 sys_uname();
uint64 sys_procinfo();
uint64 sys_statfs();
uint64 sys_kill();
uint64 sys_uptime();
uint64 sys_waitpid();
uint64 sys_signal();
uint64 sys_sigreturn();
uint64 sys_setpgid();
uint64 sys_tcsetpgrp();
uint64 sys_sync();
uint64 sys_fsstat();
uint64 sys_crash();
uint64 sys_clone();
uint64 sys_thread_exit();
uint64 sys_thread_join();
uint64 sys_gettid();
uint64 sys_futex();
uint64 sys_socket();
uint64 sys_sendto();
uint64 sys_recvfrom();
uint64 sys_netinfo();
uint64 sys_bind();
uint64 sys_connect();
uint64 sys_listen();
uint64 sys_accept();
uint64 sys_shutdown();
uint64 sys_openpty();
uint64 sys_ttyctl();
