/*
 * astra.h: Astra特有的接口 (Astra libc)
 * __syscall 直接发起系统调用: 调用号放a7, 参数放a0~a5 (见/usr/lib/crt0.s), 编号见下表
 */
#ifndef _ASTRA_H
#define _ASTRA_H

long __syscall(long num, ...);

#define SYS_brk 1
#define SYS_fork 4
#define SYS_wait 5
#define SYS_exit 6
#define SYS_sleep 7
#define SYS_getpid 8
#define SYS_exec 9
#define SYS_open 10
#define SYS_close 11
#define SYS_read 12
#define SYS_write 13
#define SYS_lseek 14
#define SYS_dup 15
#define SYS_fstat 16
#define SYS_get_dentries 17
#define SYS_mkdir 18
#define SYS_chdir 19
#define SYS_link 21
#define SYS_unlink 22
#define SYS_rename 61
#define SYS_memstat 35
#define SYS_pipe 36
#define SYS_dup2 37
#define SYS_getcwd 38
#define SYS_consmode 39
#define SYS_uname 43
#define SYS_kill 46
#define SYS_uptime 47
#define SYS_waitpid 48
#define SYS_signal 49
#define SYS_setpgid 51
#define SYS_tcsetpgrp 52

/* 开机以来的时钟滴答数 (1滴答 = 0.1秒) */
long uptime(void);
/* 睡眠n个滴答 */
int sleep_ticks(int n);
/* 控制台原始模式 (1) / 行模式 (0) */
int consmode(int raw);
/* 读目录: 返回读到的目录项个数 */
struct dirent {
	char d_name[60];
	unsigned int d_ino;
};
int getdents(int fd, struct dirent *buf, int max);

#endif
