/*
 * 来源: 本项目原创，拓展十五（网络）的测试。GPL v2。
 */
/*
	测试二十二 (Astra拓展十五) 网络: 套接字、回环地址、ICMP、ARP、UDP、TCP
	第5项需要网卡和QEMU用户态网络的网关(10.0.2.2), 不需要宿主机能上网; NET=0时跳过
	TCP经过网卡的一项使用QEMU提供的回显服务10.0.2.100:7 (见mk/qemu.mk)
	域名查询用本进程的子进程扮演服务器, 所以也不需要宿主机能上网
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

/* strncmp遇到0就停, 不能用来比较任意数据 */
static int same_bytes(uint8 *a, uint8 *b, int n)
{
	while (n-- > 0)
		if (*a++ != *b++)
			return 0;
	return 1;
}

static uint8 msg[NET_MSG_MAX + 8], buf[NET_MSG_MAX + 8];

/* 组装一个回显请求, 返回长度 */
static int echo_request(int seq, int size)
{
	memset(msg, 0, 8);
	msg[0] = 8;
	msg[6] = seq >> 8;
	msg[7] = seq;
	for (int i = 0; i < size; i++)
		msg[8 + i] = (uint8)(i * 7 + seq);
	return 8 + size;
}

/* 发一个回显请求, 等到序号与内容都一致的应答 */
static int echo(int fd, uint32 ip, int seq, int size)
{
	netaddr_t to = {ip, 0, 0}, from;
	int len = echo_request(seq, size);
	if (sys_sendto(fd, msg, len, &to) != len)
		return 0;
	for (int i = 0; i < 20; i++) {
		int n = sys_recvfrom(fd, buf, sizeof(buf), &from, 10);
		if (n < 0)
			return 0;
		if (n != len || buf[0] != 0 || buf[6] != msg[6] || buf[7] != msg[7])
			continue;
		return from.ip == ip && ip_checksum(buf, n) == 0 && same_bytes(buf + 8, msg + 8, size);
	}
	return 0;
}

static void on_usr1(int sig)
{
}

/*
	扮演域名服务器, 按顺序回答4次查询:
	1. 先发一个编号不对的应答 (应当忽略), 再发正确的: 一个别名记录, 后面是地址10.1.2.3
	2. 域名不存在   3. 不回答第一次, 客户重发后才回答   4. 截断的报文, 之后不再回答
*/
static void dns_server(int fd)
{
	uint8 q[512 + 64];
	netaddr_t from;
	for (int k = 1; k <= 4; k++) {
		int n = sys_recvfrom(fd, q, 512, &from, 100);
		if (k == 3)
			n = sys_recvfrom(fd, q, 512, &from, 100);
		if (n < 17)
			sys_exit(1);
		q[2] = 0x81, q[3] = 0x80;
		if (k == 2) {
			q[3] = 0x83;
			sys_sendto(fd, q, n, &from);
			continue;
		}
		static uint8 ans[] = {0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 9, 0, 4, 1, 'w', 0xc0, 12,
				      1, 'w', 0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 9, 0, 4, 10, 1, 2, 3};
		q[7] = 2;
		memmove(q + n, ans, sizeof(ans));
		if (k == 1) {
			q[0] ^= 0xff;
			sys_sendto(fd, q, n + sizeof(ans), &from);
			q[0] ^= 0xff;
		}
		sys_sendto(fd, q, n + sizeof(ans) - (k == 4 ? 3 : 0), &from);
	}
	sys_exit(0);
}

static int same_file(char *a, char *b)
{
	int f = (int)sys_open(a, OPEN_READ), g = (int)sys_open(b, OPEN_READ), same = f >= 0 && g >= 0;
	while (same) {
		uint32 n = sys_read(f, sizeof(msg), msg), m = sys_read(g, sizeof(buf), buf);
		same = n == m && same_bytes(msg, buf, n);
		if (n == 0)
			break;
	}
	sys_close(f);
	sys_close(g);
	return same;
}

static int run(char *path, char *a1, char *a2, char *a3)
{
	char *args[] = {path, a1, a2, a3, NULL};
	uint32 st = 1;
	int pid = (int)sys_fork();
	if (pid == 0) {
		sys_exec(path, args);
		sys_exit(127);
	}
	sys_waitpid(pid, &st, 0);
	return (int)st;
}

static void test_udp(void)
{
	uint32 lo = IP4(127, 0, 0, 1), ip;
	netaddr_t to = {lo, 0, 0}, from;
	int a = sys_socket(SOCK_UDP), b = sys_socket(SOCK_UDP), ok;
	int bport = sys_bind(b, 0);
	check(sys_bind(a, 7000) == 7000 && sys_bind(b, 7000) == NET_EADDRINUSE && bport >= 49152 && sys_bind(b, 70000) == NET_EINVAL,
	      "udp: bind a port, refuse a port in use");
	to.port = 7000;
	ok = 1;
	for (int n = 0; ok && n <= NET_MSG_MAX - 8; n += n < 8 ? 1 : 37) {
		for (int i = 0; i < n; i++)
			msg[i] = (uint8)(i * 3 + n);
		ok = sys_sendto(b, msg, n, &to) == n && sys_recvfrom(a, buf, sizeof(buf), &from, 10) == n &&
		     from.ip == lo && from.port == bport && same_bytes(msg, buf, n);
	}
	check(ok && sys_sendto(b, msg, NET_MSG_MAX - 7, &to) == NET_EMSGSIZE, "udp: datagrams of 0 to 1472 bytes keep their boundaries");
	to.port = 7001;
	check(sys_sendto(b, msg, 5, &to) == 5 && sys_recvfrom(b, buf, sizeof(buf), &from, 10) == NET_EREFUSED &&
	      sys_recvfrom(b, buf, sizeof(buf), &from, 1) == NET_EAGAIN, "udp: sending to an unused port is reported once");
	/* 接收者不读: 多出的报文被丢弃, 先到的保留 */
	to.port = 7000;
	for (int i = 0; i < 40; i++) {
		msg[0] = (uint8)i;
		sys_sendto(b, msg, 1, &to);
	}
	int got = 0;
	ok = 1;
	while (sys_recvfrom(a, buf, sizeof(buf), &from, 1) == 1)
		ok = ok && buf[0] == got++;
	check(ok && got == 16, "udp: a full receive queue drops new datagrams");

	/* 域名查询 */
	int pid = (int)sys_fork();
	if (pid == 0)
		dns_server(a);
	sys_close(a);
	ip = 0;
	check(dns_query(&to, "www.example.test", &ip) == 0 && ip == IP4(10, 1, 2, 3), "dns: ignore a wrong id, follow an alias record");
	check(dns_query(&to, "missing.test", &ip) == NET_EINVAL, "dns: a name that does not exist");
	ip = 0;
	check(dns_query(&to, "again.test", &ip) == 0 && ip == IP4(10, 1, 2, 3), "dns: the query is repeated when there is no answer");
	int r = dns_query(&to, "broken.test", &ip);
	check(r == NET_EAGAIN || r == NET_EREFUSED, "dns: a truncated answer is not used");
	check(dns_query(&to, "a..b", &ip) == NET_EINVAL && dns_query(&to, "", &ip) == NET_EINVAL &&
	      host_resolve("localhost", &ip) == 0 && ip == lo, "dns: malformed names; localhost needs no server");
	sys_waitpid(pid, NULL, 0);
	sys_close(b);
}

/* ---------------- TCP ---------------- */

#define PORT 7100

static int tcp_listen(int port, int backlog)
{
	int l = sys_socket(SOCK_TCP);
	return l >= 0 && sys_bind(l, port) == port && sys_listen(l, backlog) == 0 ? l : -1;
}

static int tcp_dial(uint32 ip, int port, int timeout)
{
	netaddr_t to = {ip, (uint16)port, 0};
	int fd = sys_socket(SOCK_TCP);
	if (fd < 0)
		return fd;
	int e = sys_connect(fd, &to, timeout);
	if (e == 0)
		return fd;
	sys_close(fd);
	return e;
}

/* 发送total字节有规律的数据 */
static int send_pattern(int fd, int total)
{
	static uint8 b[5000];
	for (int at = 0; at < total;) {
		int n = total - at < (int)sizeof(b) ? total - at : (int)sizeof(b);
		for (int i = 0; i < n; i++)
			b[i] = (uint8)((at + i) * 13 + (at + i) / 253);
		if (sys_write(fd, n, b) != (uint32)n)
			return 0;
		at += n;
	}
	return 1;
}

/* 一直读到结尾, 内容和长度都要正确 */
static int recv_pattern(int fd, int total)
{
	int at = 0, n;
	while ((n = sys_recvfrom(fd, buf, 1 + at % 1400, NULL, 100)) > 0)
		for (int i = 0; i < n; i++, at++)
			if (buf[i] != (uint8)(at * 13 + at / 253))
				return 0;
	return n == 0 && at == total;
}

/* 回显: 读到结尾为止 */
static void echo_server(int conn)
{
	int n;
	while ((n = (int)sys_read(conn, sizeof(buf), buf)) > 0)
		if (sys_write(conn, n, buf) != (uint32)n)
			sys_exit(1);
	sys_exit(0);
}

/* 一个进程发送, 一个进程接收回显 */
static int echo_through(int fd, int total)
{
	uint32 st = 1;
	int pid = (int)sys_fork();
	if (pid == 0) {
		int good = send_pattern(fd, total);
		sys_exit(!(sys_shutdown(fd) == 0 && good));
	}
	int ok = recv_pattern(fd, total);
	sys_waitpid(pid, &st, 0);
	return ok && st == 0;
}

static void test_tcp(netinfo_t *info)
{
	uint32 lo = IP4(127, 0, 0, 1), st;
	netaddr_t from, to = {lo, PORT, 0};
	int ok, n, pid, fd, conn, l = tcp_listen(PORT, 4);

	fd = sys_socket(SOCK_TCP);
	check(l >= 0 && sys_bind(fd, PORT) == NET_EADDRINUSE && sys_write(fd, 1, msg) == 0 &&
	      sys_recvfrom(fd, buf, 1, NULL, 1) == NET_EINVAL && sys_accept(fd, NULL, 1) == NET_EINVAL &&
	      sys_connect(l, &to, 1) == NET_EINVAL && sys_listen(STDOUT, 1) == NET_EINVAL,
	      "tcp: operations in the wrong state are rejected");
	sys_close(fd);
	check(tcp_dial(lo, PORT + 1, 0) == NET_EREFUSED, "tcp: connecting to an unused port is refused");
	uint64 t0 = sys_uptime();
	n = sys_accept(l, &from, 5);
	check(n == NET_EAGAIN && sys_uptime() - t0 >= 5, "tcp: accept times out");

	/* 同一个进程既是客户又是服务器: 连接在accept之前就能建立 */
	fd = tcp_dial(lo, PORT, 10);
	conn = sys_accept(l, &from, 10);
	ok = fd >= 0 && conn >= 0 && from.ip == lo && from.port >= 49152;
	ok = ok && sys_write(fd, 5, "hello") == 5 && sys_read(conn, 3, buf) == 3 && sys_read(conn, 10, buf + 3) == 2 &&
	     same_bytes(buf, (uint8 *)"hello", 5);
	check(ok, "tcp: a stream has no message boundaries");
	check(sys_shutdown(fd) == 0 && sys_read(conn, 10, buf) == 0 && sys_write(fd, 1, msg) == 0 &&
	      sys_write(conn, 3, "bye") == 3 && sys_read(fd, 10, buf) == 3 && buf[0] == 'b',
	      "tcp: after shutdown the other direction still works");
	sys_close(conn);
	check(sys_read(fd, 10, buf) == 0, "tcp: end of file after the peer closes");
	sys_close(fd);

	fd = tcp_dial(lo, PORT, 10);
	conn = sys_accept(l, NULL, 10);
	sys_write(fd, 5, "hello");
	sys_close(conn);
	check(sys_recvfrom(fd, buf, 10, NULL, 10) == NET_ERESET, "tcp: closing with unread data resets the connection");
	sys_close(fd);

	/* 缓冲区都满了以后写者睡眠; 读者开始读, 写者继续 */
	fd = tcp_dial(lo, PORT, 10);
	conn = sys_accept(l, NULL, 10);
	pid = (int)sys_fork();
	if (pid == 0) {
		sys_close(conn);
		ok = send_pattern(fd, 300000);
		sys_close(fd);
		sys_exit(!ok);
	}
	sys_close(fd);
	sys_sleep(5);
	n = sys_waitpid(pid, &st, WAIT_NOHANG);
	ok = recv_pattern(conn, 300000);
	st = 1;
	sys_waitpid(pid, &st, 0);
	check(n == 0 && ok && st == 0, "tcp: a writer waits for a slow reader, 300000 bytes arrive intact");
	sys_close(conn);

	/* 睡眠中的写者能被终止; 内核关闭它的连接 */
	fd = tcp_dial(lo, PORT, 10);
	conn = sys_accept(l, NULL, 10);
	pid = (int)sys_fork();
	if (pid == 0)
		sys_exit(!send_pattern(fd, 1000000));
	sys_close(fd);
	sys_sleep(3);
	sys_kill(pid, SIGKILL);
	sys_waitpid(pid, &st, 0);
	for (ok = 0; (n = sys_recvfrom(conn, buf, sizeof(buf), NULL, 20)) > 0;)
		ok += n;
	check(st == 128 + SIGKILL && n == 0 && ok > 8192 && ok < 1000000, "tcp: a blocked writer can be killed, what it sent still arrives");
	sys_close(conn);

	/* 很多连接: 先后200个, 同时8个 (每个由一个子进程回显) */
	ok = 1;
	for (int i = 0; ok && i < 200; i++) {
		fd = tcp_dial(lo, PORT, 20);
		conn = sys_accept(l, NULL, 20);
		ok = fd >= 0 && conn >= 0 && sys_write(fd, 4, &i) == 4 && sys_read(conn, 4, buf) == 4 && *(int *)buf == i;
		sys_close(fd);
		sys_close(conn);
	}
	check(ok, "tcp: 200 short connections, one after another");
	int server = (int)sys_fork();
	if (server == 0) {
		for (int i = 0; i < 8; i++) {
			conn = sys_accept(l, NULL, 100);
			if (sys_fork() == 0) {
				sys_close(l);
				echo_server(conn);
			}
			sys_close(conn);
		}
		while (sys_waitpid(-1, NULL, 0) > 0)
			;
		sys_exit(0);
	}
	int pids[8];
	for (int i = 0; i < 8; i++)
		if ((pids[i] = (int)sys_fork()) == 0) {
			fd = tcp_dial(lo, PORT, 100);
			sys_exit(!(fd >= 0 && echo_through(fd, 50000 + i)));
		}
	for (int i = 0; i < 8; i++) {
		st = 1;
		sys_waitpid(pids[i], &st, 0);
		ok = ok && st == 0;
	}
	sys_waitpid(server, NULL, 0);
	check(ok, "tcp: 8 clients echo 50000 bytes each at the same time");
	sys_close(l);

	/* httpd与wget */
	pid = (int)sys_fork();
	if (pid == 0) {
		char *args[] = {"/usr/bin/httpd", "-p", "7200", "/", NULL};
		sys_close(STDOUT);
		sys_exec(args[0], args);
		sys_exit(127);
	}
	for (int i = 0; i < 50 && (fd = tcp_dial(lo, 7200, 10)) < 0; i++)
		sys_sleep(1);
	sys_close(fd);
	check(run("/usr/bin/wget", "-O", "/t22", "http://localhost:7200/bin/test_none") == 1 &&
	      run("/usr/bin/wget", "-O", "/t22", "http://localhost:7200/bin/sh") == 0 && same_file("/t22", "/bin/sh"),
	      "wget downloads a file from httpd");
	sys_unlink("/t22");
	sys_kill(pid, SIGTERM);
	sys_waitpid(pid, NULL, 0);

	if (info->up) {
		fd = tcp_dial(IP4(10, 0, 2, 100), 7, 50);
		check(fd >= 0 && echo_through(fd, 200000), "tcp: 200000 bytes to an echo service and back through virtio-net");
		sys_close(fd);
		check(tcp_dial((info->ip & info->netmask) + 200, 80, 10) == NET_EAGAIN, "tcp: connecting to a missing host times out");
	}
}

void main(int argc, char *argv[])
{
	uint32 lo = IP4(127, 0, 0, 1), ip;
	netaddr_t to = {lo, 0, 0}, from;
	netinfo_t info;
	char s[16];

	fprintf(STDOUT, "test_22: network sockets and ICMP\n");

	/* 1. 地址转换 */
	check(ip_parse("10.0.2.15", &ip) && ip == IP4(10, 0, 2, 15) && strcmp(ip_str(ip, s), "10.0.2.15") == 0 &&
		  ip_parse("255.255.255.255", &ip) && ip == 0xffffffffu, "parse and print addresses");
	check(!ip_parse("1.2.3", &ip) && !ip_parse("1.2.3.256", &ip) && !ip_parse("1.2.3.4.", &ip) && !ip_parse("a", &ip),
		  "malformed addresses are rejected");

	/* 2. 回环 */
	int fd = sys_socket(SOCK_ICMP);
	int ok = fd >= 0;
	for (int i = 0; ok && i < 200; i++)
		ok = echo(fd, lo, i, i * 7 % 1473);
	check(ok, "200 echoes of different sizes through 127.0.0.1");

	/* 3. 参数检查 */
	int len = echo_request(1, 0);
	check(sys_socket(99) < 0 && sys_sendto(100, msg, len, &to) < 0 && sys_sendto(STDOUT, msg, len, &to) < 0,
		  "bad socket type, bad fd and non-socket fd are rejected");
	check(sys_sendto(fd, msg, 7, &to) == NET_EINVAL && sys_sendto(fd, msg, NET_MSG_MAX + 1, &to) == NET_EMSGSIZE,
		  "too short and too long messages are rejected");
	check(sys_sendto(fd, (void *)(1ul << 37), len, &to) < 0 && sys_sendto(fd, msg, len, (void *)16) < 0,
		  "bad user addresses are rejected");
	check(sys_read(fd, 1, buf) == 0 && sys_lseek(fd, 1, LSEEK_SET) == 0 && sys_fstat(fd, (file_stat_t *)buf) == (uint32)-1,
		  "file operations on a socket do nothing");

	/* 4. 超时、信号、两个进程各收各的 */
	uint64 t0 = sys_uptime();
	int r = sys_recvfrom(fd, buf, sizeof(buf), &from, 5);
	uint64 dt = sys_uptime() - t0;
	check(r == NET_EAGAIN && dt >= 5 && dt <= 8, "receive times out after 0.5 s");

	signal(SIGUSR1, on_usr1);
	int parent = sys_getpid();
	int child = (int)sys_fork();
	if (child == 0) {
		sys_sleep(3);
		sys_kill(parent, SIGUSR1);
		sys_exit(0);
	}
	check(sys_recvfrom(fd, buf, sizeof(buf), &from, 0) == NET_EINTR, "a signal interrupts a blocked receive");
	sys_waitpid(child, NULL, 0);

	int pids[4];
	for (int p = 0; p < 4; p++) {
		pids[p] = (int)sys_fork();
		if (pids[p] == 0) {
			int f = sys_socket(SOCK_ICMP), good = f >= 0;
			for (int i = 0; good && i < 200; i++)
				good = echo(f, lo, p * 1000 + i, 100 + p);
			sys_exit(!good);
		}
	}
	ok = 1;
	for (int p = 0; p < 4; p++) {
		uint32 st = 1;
		sys_waitpid(pids[p], &st, 0);
		ok = ok && st == 0;
	}
	check(ok, "4 processes exchange echoes at the same time");

	test_udp();
	sys_netinfo(&info);
	test_tcp(&info);

	/* 5. 经过网卡 */
	sys_netinfo(&info);
	if (info.up) {
		uint64 sent = info.tx_frames;
		ok = 1;
		for (int i = 0; ok && i < 100; i++)
			ok = echo(fd, info.gateway, i, i * 15 % 1473);
		check(ok, "100 echoes to the gateway through virtio-net");
		sys_netinfo(&info);
		check(info.tx_frames - sent >= 100 && info.tx_frames - sent <= 103, "one frame per request (plus ARP)");
		int found = 0;
		for (int i = 0; i < 8; i++)
			found |= info.arp[i].state == 2 && info.arp[i].ip == info.gateway;
		check(found, "the gateway is in the ARP cache");
		check(echo(fd, info.ip, 1, 10), "our own address is reached through loopback");
		/* 同一子网中不存在的主机: 没有应答, 不影响之后的通信 */
		check(run("/usr/bin/tftp", "10.0.2.2", "bench.c", "/t22") == 0 && same_file("/t22", "/home/demo/bench.c"),
		      "tftp downloads a file from the host");
		sys_unlink("/t22");
		check(run("/usr/bin/tftp", "10.0.2.2", "no-such-file", "/t22") == 1 && sys_open("/t22", OPEN_READ) == (uint32)-1,
		      "tftp reports a missing file and leaves nothing behind");
		to.ip = (info.ip & info.netmask) + 200;
		len = echo_request(1, 0);
		check(sys_sendto(fd, msg, len, &to) == len && sys_recvfrom(fd, buf, sizeof(buf), &from, 5) == NET_EAGAIN &&
			  echo(fd, info.gateway, 2, 10), "a missing host does not answer, others still do");
	} else {
		fprintf(STDOUT, "       no network card, skipping the gateway tests\n");
		to.ip = IP4(10, 0, 2, 2);
		len = echo_request(1, 0);
		check(sys_sendto(fd, msg, len, &to) == NET_EUNREACH, "without a card other hosts are unreachable");
	}

	/* 6. 套接字用尽、归还: 子进程退出时关闭的也算 */
	sys_close(fd);
	ok = 1;
	for (int i = 0; ok && i < 100; i++) {
		int f = sys_socket(SOCK_ICMP);
		to.ip = lo;
		len = echo_request(i, 1000);
		for (int k = 0; k < 16; k++) // 留下没有读取的报文就关闭
			ok = ok && sys_sendto(f, msg, len, &to) == len;
		sys_close(f);
	}
	for (int i = 0; ok && i < 10; i++) {
		child = (int)sys_fork();
		if (child == 0) {
			while (sys_socket(SOCK_ICMP) >= 0)
				;
			sys_exit(0);
		}
		sys_waitpid(child, NULL, 0);
	}
	sys_netinfo(&info);
	check(ok && info.nsock == 0, "sockets and packet buffers are returned on close and exit");

	if (fails == 0)
		fprintf(STDOUT, "test_22: all checks passed\n");
	else
		fprintf(STDOUT, "test_22: %d checks failed\n", fails);
	sys_exit(fails != 0);
}
