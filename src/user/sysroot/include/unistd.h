/* unistd.h: POSIX风格的系统调用包装 (Astra libc) */
#ifndef _UNISTD_H
#define _UNISTD_H

#include <stddef.h>

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

typedef int pid_t;
typedef long off_t;

ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int close(int fd);
off_t lseek(int fd, off_t offset, int whence);
int dup(int fd);
int dup2(int oldfd, int newfd);
int pipe(int fds[2]);
int unlink(const char *path);
int link(const char *oldpath, const char *newpath);
int chdir(const char *path);
char *getcwd(char *buf, size_t size);
int mkdir(const char *path, int mode);

pid_t fork(void);
int execv(const char *path, char *const argv[]);
int execvp(const char *file, char *const argv[]);
pid_t getpid(void);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned long usec);
void _exit(int status);
void *sbrk(long increment);

/* sys/wait.h 的内容也放在这里 (Astra的/include只有一层目录, #include <sys/wait.h> 会找到sys_wait.h) */
pid_t wait(int *status);
pid_t waitpid(pid_t pid, int *status, int options);
#define WNOHANG 1

#endif
