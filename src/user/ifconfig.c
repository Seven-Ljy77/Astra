/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/*
 * ifconfig: 显示网络配置、收发统计与ARP缓存
 */
#include "help.h"

static void print_mac(uint8 *m)
{
	for (int i = 0; i < 6; i++)
		fprintf(STDOUT, "%s%c%c", i ? ":" : "", "0123456789abcdef"[m[i] >> 4], "0123456789abcdef"[m[i] & 15]);
}

void main(int argc, char *argv[])
{
	netinfo_t n;
	char a[16];
	if (sys_netinfo(&n) != 0)
		sys_exit(1);
	if (n.up) {
		fprintf(STDOUT, "eth0  mac ");
		print_mac(n.mac);
		fprintf(STDOUT, "\n      address %s", ip_str(n.ip, a));
		fprintf(STDOUT, "  netmask %s\n", ip_str(n.netmask, a));
		fprintf(STDOUT, "      gateway %s", ip_str(n.gateway, a));
		fprintf(STDOUT, "  dns %s\n", ip_str(n.dns, a));
		fprintf(STDOUT, "      received %d frames, sent %d frames, dropped %d / %d\n",
			(int)n.rx_frames, (int)n.tx_frames, (int)n.rx_dropped, (int)n.tx_dropped);
	} else {
		fprintf(STDOUT, "no network card\n");
	}
	fprintf(STDOUT, "lo    address 127.0.0.1\n%d sockets in use\n", n.nsock);
	for (int i = 0; i < 8; i++) {
		if (n.arp[i].state == 0)
			continue;
		fprintf(STDOUT, "arp   %s is at ", ip_str(n.arp[i].ip, a));
		if (n.arp[i].state == 2)
			print_mac(n.arp[i].mac);
		else
			fprintf(STDOUT, "(waiting for a reply)");
		fprintf(STDOUT, "\n");
	}
	sys_exit(0);
}
