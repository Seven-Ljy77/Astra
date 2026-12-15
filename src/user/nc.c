/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/*
 * nc: 在标准输入输出与一个TCP连接之间搬运数据
 *   nc 主机 端口          连接
 *   nc -l 端口            等待一个连接
 * 例如传文件:  nc -l 9000 > b &    nc localhost 9000 < a
 * 子进程负责 标准输入 -> 连接, 读到结尾后只关闭发送方向; 父进程负责 连接 -> 标准输出。
 */
#include "help.h"

static char buf[4096];

static void die(char *what)
{
	fprintf(STDERR, "nc: %s\n", what);
	sys_exit(1);
}

void main(int argc, char *argv[])
{
	int listen = argc == 3 && strcmp(argv[1], "-l") == 0;
	int port = argc == 3 ? atoi(argv[2]) : 0;
	if (port <= 0 || port > 65535) {
		fprintf(STDERR, "usage: nc host port | nc -l port\n");
		sys_exit(2);
	}
	int fd = sys_socket(SOCK_TCP);
	if (fd < 0)
		die("cannot create socket");
	if (listen) {
		if (sys_bind(fd, port) < 0 || sys_listen(fd, 1) < 0)
			die("cannot listen on this port");
		int conn = sys_accept(fd, NULL, 0);
		if (conn < 0)
			die("interrupted");
		sys_close(fd);
		fd = conn;
	} else {
		netaddr_t to = {0, (uint16)port, 0};
		if (host_resolve(argv[1], &to.ip) < 0)
			die("unknown host");
		int e = sys_connect(fd, &to, 0);
		if (e < 0)
			die(e == NET_EREFUSED ? "connection refused" : e == NET_ETIMEDOUT ? "timed out" : "cannot connect");
	}

	int n, pid = (int)sys_fork();
	if (pid < 0)
		die("cannot fork");
	if (pid == 0) {
		while ((n = (int)sys_read(STDIN, sizeof(buf), buf)) > 0)
			if (sys_write(fd, n, buf) != (uint32)n)
				break;
		sys_shutdown(fd);
		sys_exit(0);
	}
	while ((n = sys_recvfrom(fd, buf, sizeof(buf), NULL, 0)) > 0)
		sys_write(STDOUT, n, buf);
	sys_kill(pid, SIGKILL); // 对方已经结束: 不再等键盘输入
	sys_waitpid(pid, NULL, 0);
	if (n < 0 && n != NET_EINTR)
		die("connection reset");
	sys_exit(0);
}
