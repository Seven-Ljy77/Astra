/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/*
 * nslookup: 查询域名对应的地址
 *   nslookup 域名 [服务器地址]      默认使用ifconfig显示的dns
 */
#include "help.h"

void main(int argc, char *argv[])
{
	uint32 ip;
	netaddr_t server = {0, 53, 0};
	char s[16];
	if (argc < 2 || argc > 3 || (argc == 3 && !ip_parse(argv[2], &server.ip))) {
		fprintf(STDERR, "usage: nslookup name [server]\n");
		sys_exit(2);
	}
	int r = argc == 3 ? dns_query(&server, argv[1], &ip) : host_resolve(argv[1], &ip);
	if (r < 0) {
		fprintf(STDERR, "nslookup: %s: %s\n", argv[1], r == NET_EINVAL ? "no such name" :
			r == NET_EUNREACH ? "network is unreachable" : "no answer from the server");
		sys_exit(1);
	}
	fprintf(STDOUT, "%s  %s\n", argv[1], ip_str(ip, s));
	sys_exit(0);
}
