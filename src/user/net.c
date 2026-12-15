/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 域名查询的报文格式依据 RFC 1035。
 */
/* 网络用的小工具: 地址与字符串的转换、校验和、域名查询 */
#include "help.h"

int ip_parse(char *s, uint32 *ip)
{
	uint32 v = 0;
	for (int i = 0; i < 4; i++) {
		if (i > 0 && *s++ != '.')
			return 0;
		uint32 n = 0;
		int digits = 0;
		for (; *s >= '0' && *s <= '9' && digits < 4; s++, digits++)
			n = n * 10 + (*s - '0');
		if (digits == 0 || n > 255)
			return 0;
		v = v << 8 | n;
	}
	if (*s != 0)
		return 0;
	*ip = v;
	return 1;
}

char *ip_str(uint32 ip, char *buf)
{
	char *p = buf;
	for (int i = 3; i >= 0; i--) {
		uint32 n = ip >> (8 * i) & 0xff;
		if (n >= 100)
			*p++ = '0' + n / 100;
		if (n >= 10)
			*p++ = '0' + n / 10 % 10;
		*p++ = '0' + n % 10;
		*p++ = i > 0 ? '.' : 0;
	}
	return buf;
}

uint16 ip_checksum(void *data, uint32 len)
{
	uint8 *b = data;
	uint32 sum = 0;
	for (uint32 i = 0; i < len; i++)
		sum += i % 2 ? b[i] : (uint32)b[i] << 8; // 按大端解释
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	sum = ~sum & 0xffff;
	return (uint16)(sum >> 8 | sum << 8);        // 存回内存后仍是大端
}

/* ---------------- 域名查询 ---------------- */

#define DNS_HLEN 12
#define DNS_MAX  512 // 不使用扩展时UDP报文的上限

static uint32 be16(uint8 *p) { return (uint32)p[0] << 8 | p[1]; }

/* 写一个查询A记录的报文, 返回长度; 域名不合法返回-1 */
static int dns_build(uint8 *q, uint16 id, char *name)
{
	memset(q, 0, DNS_HLEN);
	q[0] = id >> 8, q[1] = (uint8)id;
	q[2] = 1; // 请求服务器代为递归查询
	q[5] = 1; // 一个问题
	int n = DNS_HLEN;
	/* "a.bc" 写成 1 a 2 b c 0 */
	while (*name) {
		int len = 0;
		while (name[len] && name[len] != '.')
			len++;
		if (len == 0 || len > 63 || n + len + 1 > DNS_HLEN + 254)
			return -1;
		q[n++] = (uint8)len;
		for (int i = 0; i < len; i++)
			q[n++] = (uint8)name[i];
		name += len;
		if (*name == '.')
			name++;
	}
	if (n == DNS_HLEN)
		return -1;
	q[n++] = 0;
	q[n++] = 0, q[n++] = 1; // 类型A
	q[n++] = 0, q[n++] = 1; // 类IN
	return n;
}

/* 跳过一个域名 (可能以指向前文的2字节指针结尾), 返回之后的位置; 超出报文返回-1 */
static int dns_skip_name(uint8 *p, int off, int len)
{
	while (off < len) {
		if (p[off] == 0)
			return off + 1;
		if ((p[off] & 0xc0) == 0xc0)
			return off + 2;
		off += p[off] + 1;
	}
	return -1;
}

/* 解析应答: 1 找到地址, 0 域名不存在或没有A记录, -1 报文有问题 (当作没有收到) */
static int dns_parse(uint8 *r, int len, uint8 *q, int qlen, uint32 *ip)
{
	/* 编号、问题都要与查询一致, 否则可能是迟到的或者伪造的应答 */
	if (len < qlen || r[0] != q[0] || r[1] != q[1] || !(r[2] & 0x80) || be16(r + 4) != 1)
		return -1;
	for (int i = DNS_HLEN; i < qlen; i++)
		if ((r[i] | 0x20) != (q[i] | 0x20)) // 字母不分大小写
			return -1;
	int code = r[3] & 15;
	if (code != 0)
		return code == 3 ? 0 : -1;
	int off = qlen;
	for (uint32 n = be16(r + 6); n > 0; n--) {
		off = dns_skip_name(r, off, len);
		if (off < 0 || off + 10 > len)
			return -1;
		uint32 type = be16(r + off), class = be16(r + off + 2);
		int rdlen = (int)be16(r + off + 8);
		off += 10;
		if (off + rdlen > len)
			return -1;
		if (type == 1 && class == 1 && rdlen == 4) {
			*ip = be16(r + off) << 16 | be16(r + off + 2);
			return 1;
		}
		off += rdlen; // 别名 (CNAME) 等其他记录: 服务器会把最终的地址放在后面
	}
	return 0;
}

int dns_query(netaddr_t *server, char *name, uint32 *ip)
{
	uint8 q[DNS_HLEN + 264], r[DNS_MAX];
	uint64 t;
	asm volatile("rdtime %0" : "=r"(t));
	int qlen = dns_build(q, (uint16)(t ^ t >> 16), name);
	if (qlen < 0)
		return NET_EINVAL;
	int fd = sys_socket(SOCK_UDP), ret = NET_EAGAIN;
	if (fd < 0)
		return fd;
	for (int try = 0; try < 3 && ret == NET_EAGAIN; try++) {
		int e = sys_sendto(fd, q, qlen, server);
		if (e < 0) {
			ret = e;
			break;
		}
		uint64 end = sys_uptime() + 20; // 每次最多等2秒
		for (uint64 now; (now = sys_uptime()) < end;) {
			netaddr_t from;
			int n = sys_recvfrom(fd, r, sizeof(r), &from, (uint32)(end - now));
			if (n == NET_EINTR || n == NET_EREFUSED) {
				ret = n;
				break;
			}
			if (n < 0)
				break;
			if (from.ip != server->ip || from.port != server->port)
				continue;
			int got = dns_parse(r, n, q, qlen, ip);
			if (got >= 0) {
				ret = got ? 0 : NET_EINVAL;
				break;
			}
		}
	}
	sys_close(fd);
	return ret;
}

int host_resolve(char *host, uint32 *ip)
{
	netinfo_t info;
	if (ip_parse(host, ip))
		return 0;
	if (strcmp(host, "localhost") == 0) {
		*ip = IP4(127, 0, 0, 1);
		return 0;
	}
	if (sys_netinfo(&info) != 0 || !info.up)
		return NET_EUNREACH;
	netaddr_t server = {info.dns, 53, 0};
	return dns_query(&server, host, ip);
}
