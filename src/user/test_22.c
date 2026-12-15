/*
 * 来源: 本项目原创，拓展十五（网络）的测试。GPL v2。
 */
/*
	测试二十二 (Astra拓展十五) 网络: 套接字、回环地址、ICMP、ARP
	第5项需要网卡和QEMU用户态网络的网关(10.0.2.2), 不需要宿主机能上网; NET=0时跳过
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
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
		return from.ip == ip && ip_checksum(buf, n) == 0 && strncmp((char *)buf + 8, (char *)msg + 8, size) == 0;
	}
	return 0;
}

static void on_usr1(int sig)
{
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
