/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 十进制到二进制的精确转换是公开的算法 (写成两个大整数的商, 逐位做除法); 没有使用其他项目的代码。
 */
/*
 * float.c: 浮点常量的词法值 -> IEEE 754 的二进制表示
 *
 * 1.1 这样的数不能用二进制精确表示, C标准要求取最接近的那个。先用double乘以10的幂会有误差,
 * 所以这里把它写成两个大整数的商 N / M, 用长除法求出前64位, 再看余数是不是0, 据此做一次舍入。
 * float常量直接按24位舍入: 先转成double再转成float会舍入两次, 偶尔差一个最低位。
 *
 * libc.c里的strtod用的是同样的方法
 */
#include "gcc.h"

#define MAX_DIGITS 800   // 能影响舍入结果的十进制位数不超过768位, 更多的只看是否为0
#define WORDS 100        // 800位十进制数或5的1130次方, 再左移64位

typedef struct Big {
	int n;               // 使用的字数 (最高的字非0)
	uint32_t w[WORDS];
} Big;

static void big_muladd(Big *b, uint32_t m, uint32_t a)
{
	uint64_t carry = a;
	for (int i = 0; i < b->n; i++) {
		carry += (uint64_t)b->w[i] * m;
		b->w[i] = (uint32_t)carry;
		carry >>= 32;
	}
	if (carry)
		b->w[b->n++] = (uint32_t)carry;
}

static int big_bits(Big *b)
{
	int bits = b->n * 32;
	for (uint32_t top = b->w[b->n - 1]; !(top >> 31); top <<= 1)
		bits--;
	return bits;
}

static void big_shl(Big *b, int s)
{
	int words = s / 32, bits = s % 32;
	b->w[b->n] = 0;
	for (int i = b->n + words; i >= 0; i--) {
		uint32_t hi = i - words >= 0 ? b->w[i - words] : 0;
		uint32_t lo = i - words - 1 >= 0 ? b->w[i - words - 1] : 0;
		b->w[i] = bits ? hi << bits | lo >> (32 - bits) : hi;
	}
	b->n += words + 1;
	while (b->n > 0 && b->w[b->n - 1] == 0)
		b->n--;
}

static int big_cmp(Big *a, Big *b)
{
	if (a->n != b->n)
		return a->n < b->n ? -1 : 1;
	for (int i = a->n - 1; i >= 0; i--)
		if (a->w[i] != b->w[i])
			return a->w[i] < b->w[i] ? -1 : 1;
	return 0;
}

static void big_sub(Big *a, Big *b)
{
	int64_t borrow = 0;
	for (int i = 0; i < a->n; i++) {
		borrow += (int64_t)a->w[i] - (i < b->n ? b->w[i] : 0);
		a->w[i] = (uint32_t)borrow;
		borrow >>= 32;
	}
	while (a->n > 0 && a->w[a->n - 1] == 0)
		a->n--;
}

/* (m + 不足1的零头) * 2^e, m的最高位是1 -> 按最近偶数舍入后的二进制表示 */
static uint64_t pack(uint64_t m, int e, bool sticky, bool single)
{
	int p = single ? 24 : 53, emin = single ? -126 : -1022;
	uint64_t inf = single ? 0x7f800000 : 0x7ffull << 52;
	int exp = e + 63;                       // 值 = 1.xxx * 2^exp
	if (exp > -emin + 1)
		return inf;
	int drop = 64 - p + (exp < emin ? emin - exp : 0);   // 非规格化数保留的位更少
	if (drop > 64)
		return 0;
	uint64_t q = drop == 64 ? 0 : m >> drop;
	uint64_t rem = drop == 64 ? m : m & (((uint64_t)1 << drop) - 1);
	uint64_t half = (uint64_t)1 << (drop - 1);
	if (rem > half || (rem == half && (sticky || (q & 1))))
		q++;
	/* 进位会自然地进到指数里: 1.11..1 -> 10.0 */
	uint64_t bits = exp < emin ? q : ((uint64_t)(exp - emin) << (p - 1)) + q;
	return bits > inf ? inf : bits;
}

static int hex_value(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* 读指数 (正负号 + 数字), 很大的数不再累加 */
static int read_exp(char **pp)
{
	char *p = *pp;
	int sign = 1, v = 0;
	if (*p == '+' || *p == '-')
		sign = *p++ == '-' ? -1 : 1;
	for (; *p >= '0' && *p <= '9'; p++)
		if (v < 100000)
			v = v * 10 + *p - '0';
	*pp = p;
	return sign * v;
}

static bool exp_follows(char *p, char e)
{
	if ((*p | 32) != e)
		return false;
	p++;
	if (*p == '+' || *p == '-')
		p++;
	return *p >= '0' && *p <= '9';
}

/* 十六进制浮点数 0x1.8p3: 本来就是二进制, 只需要舍入 */
static bool parse_hex_float(char *p, char **end, bool single, uint64_t *bits)
{
	uint64_t m = 0;
	int e = 0;
	bool sticky = false, point = false, any = false;
	for (;; p++) {
		if (*p == '.' && !point) {
			point = true;
			continue;
		}
		int d = hex_value(*p);
		if (d < 0)
			break;
		any = true;
		if (m >> 60) {      // 已经有足够的位
			sticky |= d != 0;
			e += point ? 0 : 4;
		} else {
			m = m << 4 | d;
			e -= point ? 4 : 0;
		}
	}
	if (!any || !exp_follows(p, 'p'))
		return false;
	p++;
	e += read_exp(&p);
	*end = p;
	if (m == 0) {
		*bits = 0;
		return true;
	}
	while (!(m >> 63))
		m <<= 1, e--;
	*bits = pack(m, e, sticky, single);
	return true;
}

/*
 * 解析p处的浮点常量, *end指向数字之后 (后缀之前)。single: 结果是float的32位表示, 否则是double的64位
 */
bool parse_float(char *p, char **end, bool single, uint64_t *bits)
{
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
		return parse_hex_float(p + 2, end, single, bits);

	static Big n, m;        // 比较大, 不放在栈上
	n.n = 0;
	int nd = 0, e = 0;      // 值 = 前nd位数字组成的整数 * 10^e
	bool point = false, any = false, more = false;
	for (;; p++) {
		if (*p == '.' && !point) {
			point = true;
			continue;
		}
		if (*p < '0' || *p > '9')
			break;
		any = true;
		int d = *p - '0';
		if (nd < MAX_DIGITS) {
			if (nd || d) {      // 开头的0不算
				big_muladd(&n, 10, d);
				nd++;
			}
			e -= point;
		} else {
			more |= d != 0;
			e += !point;
		}
	}
	if (!any)
		return false;
	if (exp_follows(p, 'e')) {
		p++;
		e += read_exp(&p);
	}
	*end = p;
	if (n.n == 0 || nd + e < -330) {
		*bits = 0;
		return true;
	}
	if (nd + e > 310) {
		*bits = single ? 0x7f800000 : 0x7ffull << 52;
		return true;
	}

	/* 10^e = 5^e * 2^e: 5的幂乘到分子或分母上, 2的幂留到最后 */
	m.n = 1;
	m.w[0] = 1;
	for (int i = 0; i < (e < 0 ? -e : e); i++)
		big_muladd(e < 0 ? &m : &n, 5, 0);
	/* 对齐, 使 2^63 < n * 2^s / m < 2^65, 然后逐位求商 */
	int s = 64 - (big_bits(&n) - big_bits(&m));
	big_shl(&m, 64);
	if (s >= 0)
		big_shl(&n, s);
	else
		big_shl(&m, -s);
	uint64_t q = 0;
	int steps = 0;
	while (!(q >> 63)) {
		q <<= 1;
		if (big_cmp(&n, &m) >= 0) {
			big_sub(&n, &m);
			q |= 1;
		}
		big_shl(&n, 1);
		steps++;
	}
	/* 第一步得到的是2^64那一位 */
	*bits = pack(q, e - s + 65 - steps, n.n > 0 || more, single);
	return true;
}
