/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 协议依据 RFC 1350 (TFTP)。
 */
/*
 * tftp: 用UDP从另一台主机下载文件
 *   tftp 主机 远程文件 [本地文件]
 * QEMU的网关10.0.2.2自带一个只读的TFTP服务器, 提供宿主机上SHARE目录 (见mk/qemu.mk) 里的文件,
 * 所以这也是把文件从宿主机拷进正在运行的Astra的办法: tftp 10.0.2.2 hello.c
 *
 * 每个数据块512字节, 收到一块就确认一块; 不满512字节的块是最后一块。
 * 丢失的报文靠超时重发上一个确认来恢复。重复收到的块直接忽略: 如果也确认一次, 服务器会把下一块也发两遍,
 * 此后每一块都变成两份 (RFC 1123 4.2.3.1 节)。
 */
#include "help.h"

#define BLOCK 512
#define TRIES 5

enum { RRQ = 1, DATA = 3, ACK = 4, ERROR = 5 };

static int out = -1;
static char *out_name;

static void die(char *what)
{
	fprintf(STDERR, "tftp: %s\n", what);
	if (out >= 0) {
		sys_close(out);
		sys_unlink(out_name); // 不留下只有一半的文件
	}
	sys_exit(1);
}

void main(int argc, char *argv[])
{
	if (argc < 3 || argc > 4 || strlen(argv[2]) > 200) {
		fprintf(STDERR, "usage: tftp host remote-file [local-file]\n");
		sys_exit(2);
	}
	netaddr_t server = {0, 69, 0}, from;
	if (host_resolve(argv[1], &server.ip) < 0)
		die("unknown host");
	out_name = argc == 4 ? argv[3] : argv[2];
	for (char *p = argv[2]; argc == 3 && *p; p++)
		if (*p == '/')
			out_name = p + 1;

	int fd = sys_socket(SOCK_UDP);
	if (fd < 0)
		die("cannot create socket");

	/* 请求: 操作码 文件名 0 "octet" 0 */
	uint8 req[256], pkt[4 + BLOCK + 1];
	int n = 2, reqlen;
	req[0] = 0, req[1] = RRQ;
	strcpy((char *)req + n, argv[2]);
	n += strlen(argv[2]) + 1;
	strcpy((char *)req + n, "octet");
	reqlen = n + 6;

	uint32 block = 0, total = 0; // block: 已经收到的最后一块
	int tries = 0, connected = 0, resend = 1;
	uint64 start = sys_uptime();
	while (1) {
		if (resend && sys_sendto(fd, req, reqlen, &server) < 0)
			die("network is unreachable");
		resend = 0;
		n = sys_recvfrom(fd, pkt, sizeof(pkt), &from, 10);
		if (n == NET_EINTR)
			die("interrupted");
		if (n == NET_EREFUSED)
			die("no TFTP server there");
		if (n < 0) {
			if (++tries == TRIES)
				die("timed out");
			resend = 1;
			continue;
		}
		/* 服务器从一个新的端口回答, 之后只认这个端口 */
		if (n < 4 || from.ip != server.ip || (connected && from.port != server.port))
			continue;
		if (pkt[1] == ERROR) {
			pkt[n < (int)sizeof(pkt) ? n : (int)sizeof(pkt) - 1] = 0;
			die((char *)pkt + 4);
		}
		if (pkt[1] != DATA || n > 4 + BLOCK)
			continue;
		server.port = from.port;
		connected = 1;
		uint32 got = (uint32)pkt[2] << 8 | pkt[3];
		if (got != ((block + 1) & 0xffff))
			continue;
		if (out < 0 && (out = (int)sys_open(out_name, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC)) < 0)
			die("cannot create the local file");
		if (n > 4 && sys_write(out, n - 4, pkt + 4) != (uint32)(n - 4))
			die("write failed");
		block++;
		total += n - 4;
		tries = 0;
		resend = 1;
		/* 确认最后收到的一块 (也是下一轮超时后重发的内容) */
		req[0] = 0, req[1] = ACK, req[2] = (uint8)(block >> 8), req[3] = (uint8)block;
		reqlen = 4;
		if (n < 4 + BLOCK) {
			sys_sendto(fd, req, reqlen, &server);
			break;
		}
	}
	sys_close(out);
	fprintf(STDOUT, "%s: %d bytes in %d ticks\n", out_name, total, (int)(sys_uptime() - start));
	sys_exit(0);
}
