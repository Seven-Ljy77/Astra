/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * kill: 向进程发送信号
 *   kill pid...                 发送SIGKILL (与引入信号机制之前的行为一致)
 *   kill -INT pid...            发送指定的信号, 名字: HUP INT KILL TERM USR1 USR2 CONT STOP TSTP TTIN, 也可以写编号 (kill -2 pid)
 *   kill -TERM -pgid            pid为负数时发给整个进程组 (ps的PGID列)
 * 内核只在目标进程上标记信号并唤醒它, 目标进程在返回用户态之前处理 (默认动作: CONT继续, STOP TSTP TTIN停止, 其余终止, 退出码128+信号号)
 */
#include "help.h"

static struct { char *name; int sig; } sig_names[] = {
	{"HUP", SIGHUP}, {"INT", SIGINT}, {"KILL", SIGKILL}, {"TERM", SIGTERM}, {"USR1", SIGUSR1}, {"USR2", SIGUSR2},
	{"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP}, {"TTIN", SIGTTIN},
};

/* 解析 "-INT" / "-SIGINT" / "-2", 失败返回-1 */
static int parse_sig(char *s)
{
	s++; /* 跳过 '-' */
	if (s[0] >= '0' && s[0] <= '9')
		return atoi(s);
	if (s[0] == 'S' && s[1] == 'I' && s[2] == 'G')
		s += 3;
	for (uint32 i = 0; i < sizeof(sig_names) / sizeof(sig_names[0]); i++)
		if (strcmp(s, sig_names[i].name) == 0)
			return sig_names[i].sig;
	return -1;
}

/* 解析pid, 可以是负数 (进程组) */
static int parse_pid(char *s)
{
	return s[0] == '-' ? -atoi(s + 1) : atoi(s);
}

void main(int argc, char *argv[])
{
	int sig = SIGKILL, first = 1;
	/* 第一个参数以'-'开头且后面还有参数时, 它是信号 */
	if (argc >= 3 && argv[1][0] == '-') {
		sig = parse_sig(argv[1]);
		if (sig <= 0) {
			fprintf(STDERR, "kill: unknown signal %s\n", argv[1]);
			sys_exit(1);
		}
		first = 2;
	}
	if (argc <= first) {
		fprintf(STDERR, "usage: kill [-INT|-KILL|-TERM|-USR1|-USR2|-N] pid|-pgid...\n");
		sys_exit(1);
	}
	int ret = 0;
	for (int i = first; i < argc; i++) {
		int pid = parse_pid(argv[i]);
		if (pid == 0 || sys_kill(pid, sig) != 0) {
			fprintf(STDERR, "kill: (%s) no such process or not permitted\n", argv[i]);
			ret = 1;
		}
	}
	sys_exit(ret);
}
