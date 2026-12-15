/*
 * signal.c: 信号演示 —— 安装SIGUSR1处理函数并给自己发信号; 子进程忽略SIGINT、被SIGKILL终止, 父进程看到 128+9
 * 用法: gcc /home/demo/signal.c -o signal && ./signal
 * (运行 ./signal wait 会一直等待, 可以按 Ctrl-C 看处理函数的效果)
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int got_usr1;
static volatile int got_int;

static void on_usr1(int sig)
{
	got_usr1++;
	(void)sig;
}

static void on_int(int sig)
{
	got_int = sig;
}

int main(int argc, char **argv)
{
	signal(SIGUSR1, on_usr1);
	for (int i = 0; i < 3; i++)
		raise(SIGUSR1);
	printf("SIGUSR1 handler ran %d times\n", got_usr1);

	/* 子进程设置好"忽略SIGINT"之后通过管道告诉父进程, 父进程再发信号 (否则可能来不及设置) */
	int ready[2];
	pipe(ready);
	pid_t child = fork();
	if (child == 0) {
		signal(SIGINT, SIG_IGN);
		write(ready[1], "r", 1);
		for (;;)
			sleep(1);
	}
	char c;
	read(ready[0], &c, 1);
	kill(child, SIGINT);    /* 被忽略 */
	sleep(1);
	kill(child, SIGKILL);   /* 不能被忽略 */
	int st;
	waitpid(child, &st, 0);
	if (WIFSIGNALED(st))
		printf("child %s by signal %d (status %d)\n", "killed", WTERMSIG(st), st);
	else
		printf("child exited with %d\n", st);

	if (argc > 1 && strcmp(argv[1], "wait") == 0) {
		signal(SIGINT, on_int);
		printf("press Ctrl-C ...\n");
		while (!got_int)
			sleep(1);
		printf("caught SIGINT (%d), exiting normally\n", got_int);
	}
	return 0;
}
