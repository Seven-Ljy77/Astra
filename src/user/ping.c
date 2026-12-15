/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/*
 * ping: 用ICMP回显测试能否到达一台主机, 以及往返时间
 *   ping [-c 次数] [-s 数据字节数] 地址或域名      默认4次, 56字节; Ctrl-C提前结束
 * 例: ping 10.0.2.2 (网关), ping 127.0.0.1 (本机)
 */
#include "help.h"

static volatile int stop;

static void on_int(int sig)
{
	stop = 1;
}

static uint64 now_us(void)
{
	uint64 t;
	asm volatile("rdtime %0" : "=r"(t));
	return t / 10; // time寄存器是10MHz
}

static int number(char *s, int max)
{
	int n = 0;
	if (*s == 0)
		return -1;
	for (; *s; s++) {
		if (*s < '0' || *s > '9' || (n = n * 10 + (*s - '0')) > max)
			return -1;
	}
	return n;
}

static void print_ms(uint64 us)
{
	fprintf(STDOUT, "%d.%d%d%d ms", (int)(us / 1000), (int)(us / 100 % 10), (int)(us / 10 % 10), (int)(us % 10));
}

void main(int argc, char *argv[])
{
	int count = 4, size = 56, i;
	for (i = 1; i + 1 < argc && argv[i][0] == '-'; i += 2) {
		if (strcmp(argv[i], "-c") == 0)
			count = number(argv[i + 1], 100000);
		else if (strcmp(argv[i], "-s") == 0)
			size = number(argv[i + 1], NET_MSG_MAX - 8);
		else
			break;
	}
	netaddr_t to = {0}, from;
	if (i != argc - 1 || count < 1 || size < 0) {
		fprintf(STDERR, "usage: ping [-c count] [-s size] address (size <= %d)\n", NET_MSG_MAX - 8);
		sys_exit(2);
	}
	if (host_resolve(argv[i], &to.ip) < 0) {
		fprintf(STDERR, "ping: %s: unknown host\n", argv[i]);
		sys_exit(2);
	}
	int fd = sys_socket(SOCK_ICMP);
	if (fd < 0) {
		fprintf(STDERR, "ping: cannot create socket\n");
		sys_exit(2);
	}
	signal(SIGINT, on_int);

	char *host = argv[i], ip[16];
	uint8 msg[NET_MSG_MAX], buf[NET_MSG_MAX];
	int sent = 0, got = 0;
	uint64 min = (uint64)-1, max = 0, total = 0;
	fprintf(STDOUT, "PING %s (%s): %d data bytes\n", host, ip_str(to.ip, ip), size);

	for (int seq = 1; seq <= count && !stop; seq++) {
		memset(msg, 0, 8);
		msg[0] = 8; // 回显请求; 标识符和校验和由内核填写
		msg[6] = seq >> 8;
		msg[7] = seq;
		for (int k = 0; k < size; k++)
			msg[8 + k] = (uint8)(k + seq);
		uint64 start = now_us();
		int r = sys_sendto(fd, msg, 8 + size, &to);
		if (r < 0) {
			fprintf(STDERR, "ping: %s\n", r == NET_EUNREACH ? "network is unreachable" : "send failed");
			sys_exit(2);
		}
		sent++;
		int wait = 10; // 最多等1秒
		while (wait > 0 && !stop) {
			uint64 t0 = sys_uptime();
			int n = sys_recvfrom(fd, buf, sizeof(buf), &from, wait);
			wait -= (int)(sys_uptime() - t0);
			if (n == NET_EAGAIN) {
				fprintf(STDOUT, "no reply to seq %d\n", seq);
				break;
			}
			if (n < 8)
				break; // 被信号打断
			if (buf[0] == 3 || buf[0] == 11) {
				fprintf(STDOUT, "from %s: %s\n", ip_str(from.ip, ip), buf[0] == 3 ? "destination unreachable" : "time exceeded");
				break;
			}
			if ((buf[6] << 8 | buf[7]) != (seq & 0xffff))
				continue; // 前面某一次迟到的应答
			uint64 us = now_us() - start;
			int same = n == 8 + size;
			for (int k = 8; same && k < n; k++)
				same = buf[k] == msg[k];
			fprintf(STDOUT, "%d bytes from %s: seq=%d ttl=%d time=", n, ip_str(from.ip, ip), seq, from.ttl);
			print_ms(us);
			fprintf(STDOUT, same ? "\n" : " (wrong data!)\n");
			if (same) {
				got++;
				total += us;
				if (us < min)
					min = us;
				if (us > max)
					max = us;
			}
			break;
		}
		if (seq < count && !stop)
			sys_sleep(10);
	}
	fprintf(STDOUT, "%d sent, %d received", sent, got);
	if (got > 0) {
		fprintf(STDOUT, ", min/avg/max = ");
		print_ms(min);
		fprintf(STDOUT, " / ");
		print_ms(total / got);
		fprintf(STDOUT, " / ");
		print_ms(max);
	}
	fprintf(STDOUT, "\n");
	sys_exit(got == sent ? 0 : 1);
}
