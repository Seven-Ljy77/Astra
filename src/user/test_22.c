/*
 * 来源: 本项目原创，拓展十五（网络）的测试。GPL v2。
 */
/*
	测试二十二 (Astra拓展十五) 网络: 套接字、回环地址、ICMP、ARP
	第5项需要网卡和QEMU用户态网络的网关(10.0.2.2), 不需要宿主机能上网; NET=0时跳过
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
		check(run("/bin/tftp", "10.0.2.2", "bench.c", "/t22") == 0 && same_file("/t22", "/demo/bench.c"),
		      "tftp downloads a file from the host");
		sys_unlink("/t22");
		check(run("/bin/tftp", "10.0.2.2", "no-such-file", "/t22") == 1 && sys_open("/t22", OPEN_READ) == (uint32)-1,
		      "tftp reports a missing file and leaves nothing behind");
		to.ip = (info.ip & info.netmask) + 200;
		len = echo_request(1, 0);
		check(sys_sendto(fd, msg, len, &to) == len && sys_recvfrom(fd, buf, sizeof(buf), &from, 5) == NET_EAGAIN &&
			  echo(fd, info.gateway, 2, 10), "a missing host does not answer, others still do");
	} else {
		fprintf(STDOUT, "       no network card, skipping the gateway tests\n");
		to.ip = IP4(10, 0, 2, 2);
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
