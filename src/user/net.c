/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/* 网络用的小工具: 地址与字符串的转换、校验和 */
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
