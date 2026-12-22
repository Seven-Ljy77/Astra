/*
 * 来源: 本项目原创，拓展十九（编程助手 astracode）。GPL v2。
 * 参考: JSON 的语法依据 RFC 8259，UTF-8 依据 RFC 3629。
 */
/* JSON的读取与字符串转义, 接口说明见json.h */
#include "json.h"

#define MAX_DEPTH 64 // 嵌套层数的上限: 递归不能把用户栈用完

static char *skip_space(char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

static int hex4(char *p) // 4个十六进制数字, 不合法返回-1
{
	int v = 0;
	for (int i = 0; i < 4; i++) {
		char c = p[i];
		int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
		if (d < 0)
			return -1;
		v = v << 4 | d;
	}
	return v;
}

static char *string_end(char *p) // p指向开头的引号
{
	for (p++; *p != '"'; p++) {
		if ((uint8)*p < 32)
			return NULL; // 包括提前结束
		if (*p == '\\') {
			p++;
			if (*p == 'u') {
				if (hex4(p + 1) < 0)
					return NULL;
				p += 4;
			} else if (*p == 0 || strchr("\"\\/bfnrt", *p) == NULL)
				return NULL;
		}
	}
	return p + 1;
}

static char *digits(char *p) // 至少一个数字
{
	if (p == NULL || *p < '0' || *p > '9')
		return NULL;
	while (*p >= '0' && *p <= '9')
		p++;
	return p;
}

static char *value_end(char *p, int depth)
{
	p = skip_space(p);
	if (*p == '"')
		return string_end(p);
	if (*p == '{' || *p == '[') {
		char close = *p == '{' ? '}' : ']';
		if (depth == MAX_DEPTH)
			return NULL;
		p = skip_space(p + 1);
		if (*p == close)
			return p + 1;
		while (1) {
			if (close == '}') {
				if (*p != '"' || (p = string_end(p)) == NULL)
					return NULL;
				p = skip_space(p);
				if (*p++ != ':')
					return NULL;
			}
			if ((p = value_end(p, depth + 1)) == NULL)
				return NULL;
			p = skip_space(p);
			if (*p == close)
				return p + 1;
			if (*p++ != ',')
				return NULL;
			p = skip_space(p);
		}
	}
	if (strncmp(p, "true", 4) == 0 || strncmp(p, "null", 4) == 0)
		return p + 4;
	if (strncmp(p, "false", 5) == 0)
		return p + 5;
	/* 数字 */
	if (*p == '-')
		p++;
	p = digits(p);
	if (p && *p == '.')
		p = digits(p + 1);
	if (p && (*p | 32) == 'e') {
		p++;
		p = digits(*p == '+' || *p == '-' ? p + 1 : p);
	}
	return p;
}

char *json_end(char *p) { return value_end(p, 0); }

int json_valid(char *s)
{
	s = json_end(s);
	return s != NULL && *skip_space(s) == 0;
}

char *json_get(char *obj, char *key)
{
	int n = strlen(key);
	if (obj == NULL || *(obj = skip_space(obj)) != '{')
		return NULL;
	char *p = skip_space(obj + 1);
	while (*p == '"') {
		char *end = string_end(p);
		/* 用到的成员名都是普通的ASCII字符, 直接比较原文 */
		int same = end - p == n + 2 && strncmp(p + 1, key, n) == 0;
		p = skip_space(skip_space(end) + 1);
		if (same)
			return p;
		p = skip_space(json_end(p));
		if (*p == ',')
			p = skip_space(p + 1);
	}
	return NULL;
}

char *json_item(char *arr, int i)
{
	if (arr == NULL || *(arr = skip_space(arr)) != '[')
		return NULL;
	char *p = skip_space(arr + 1);
	while (*p != ']') {
		if (i-- == 0)
			return p;
		p = skip_space(json_end(p));
		if (*p == ',')
			p = skip_space(p + 1);
	}
	return NULL;
}

static int utf8_encode(uint32 c, char *d)
{
	if (c < 0x80) {
		d[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		d[0] = (char)(0xc0 | c >> 6);
		d[1] = (char)(0x80 | (c & 63));
		return 2;
	}
	if (c < 0x10000) {
		d[0] = (char)(0xe0 | c >> 12);
		d[1] = (char)(0x80 | (c >> 6 & 63));
		d[2] = (char)(0x80 | (c & 63));
		return 3;
	}
	d[0] = (char)(0xf0 | c >> 18);
	d[1] = (char)(0x80 | (c >> 12 & 63));
	d[2] = (char)(0x80 | (c >> 6 & 63));
	d[3] = (char)(0x80 | (c & 63));
	return 4;
}

int json_str(char *p, char *dst, uint32 size)
{
	uint32 n = 0;
	if (p == NULL || *(p = skip_space(p)) != '"')
		return -1;
	for (p++; *p != '"'; p++) {
		if (n + 5 > size)
			return -2;
		if (*p != '\\') {
			dst[n++] = *p;
			continue;
		}
		p++;
		if (*p == 'u') {
			uint32 c = hex4(p + 1);
			p += 4;
			if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u') { // 一对代理项表示一个字符
				uint32 low = hex4(p + 3);
				if (low >= 0xdc00 && low < 0xe000) {
					c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
					p += 6;
				}
			}
			if (c == 0 || (c >= 0xd800 && c < 0xe000))
				c = '?'; // 不能放进以\0结尾的字符串, 或者不是字符
			n += utf8_encode(c, dst + n);
		} else {
			char *esc = "bfnrt", *to = "\b\f\n\r\t", *q = strchr(esc, *p);
			dst[n++] = q ? to[q - esc] : *p;
		}
	}
	dst[n] = 0;
	return (int)n;
}

int utf8_decode(char *s, uint32 len, uint32 *cp)
{
	uint8 c = (uint8)s[0];
	int n = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
	if (n == 0 || (uint32)n > len)
		return 0;
	uint32 v = n == 1 ? c : c & (0x7f >> n);
	for (int i = 1; i < n; i++) {
		if (((uint8)s[i] & 0xc0) != 0x80)
			return 0;
		v = v << 6 | ((uint8)s[i] & 63);
	}
	if ((n == 3 && (v < 0x800 || (v >= 0xd800 && v < 0xe000))) || (n == 4 && (v < 0x10000 || v > 0x10ffff)))
		return 0;
	*cp = v;
	return n;
}

int json_quote(char *dst, uint32 size, char *src, uint32 len)
{
	uint32 n = 0;
	if (size < 2)
		return -1;
	dst[n++] = '"';
	for (uint32 i = 0; i < len;) {
		uint32 cp;
		int k = utf8_decode(src + i, len - i, &cp);
		if (n + 8 > size)
			return -1;
		if (k == 0) {
			dst[n++] = '?';
			i++;
			continue;
		}
		char *esc = "\"\\\n\r\t", *to = "\"\\nrt", *q = cp && cp < 128 ? strchr(esc, (char)cp) : NULL;
		if (q) {
			dst[n++] = '\\';
			dst[n++] = to[q - esc];
		} else if (cp < 32) {
			memmove(dst + n, "\\u00", 4);
			dst[n + 4] = (char)('0' + (cp >> 4));
			dst[n + 5] = "0123456789abcdef"[cp & 15];
			n += 6;
		} else {
			memmove(dst + n, src + i, k);
			n += k;
		}
		i += k;
	}
	dst[n++] = '"';
	return (int)n;
}
