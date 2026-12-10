/* signal.h (Astra libc): 信号编号与Linux一致, 见拓展七 */
#ifndef _SIGNAL_H
#define _SIGNAL_H

#define SIGINT  2
#define SIGKILL 9
#define SIGUSR1 10
#define SIGUSR2 12
#define SIGTERM 15

typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

sighandler_t signal(int sig, sighandler_t handler);
int kill(int pid, int sig);
int raise(int sig);

#endif
