/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: 长除法是 Knuth《The Art of Computer Programming》第 2 卷 4.3.1 节的算法 D; 浮点数格式依据 IEEE 754。
 */
/*
	任意精度整数, 以及浮点数与十进制之间的精确转换

	大整数用"符号 + 绝对值"表示, 绝对值是2^32进制的数组, 低位在前。能放进63位的结果总是变回小整数。
	浮点数的转换不使用任何近似: 把它写成两个大整数的商再做除法, 所以每次都正确舍入, 结果与CPython一致。
*/
#include "py.h"

typedef uint32_t u32;
typedef uint64_t u64;

/* ---------------- 绝对值的运算: 数组d, 长度n (最高位不为0) ---------------- */

static u32 *mag_new(size_t n) { return gc_atomic((n + 1) * 4); }

static int mag_norm(const u32 *d, int n)
{
	while (n > 0 && d[n - 1] == 0)
		n--;
	return n;
}

static int mag_cmp(const u32 *a, int an, const u32 *b, int bn)
{
	if (an != bn)
		return an < bn ? -1 : 1;
	for (int i = an - 1; i >= 0; i--)
		if (a[i] != b[i])
			return a[i] < b[i] ? -1 : 1;
	return 0;
}

/* r可以与a相同; r至少有max(an,bn)+1位 */
static int mag_add(u32 *r, const u32 *a, int an, const u32 *b, int bn)
{
	if (an < bn) {
		const u32 *t = a; a = b; b = t;
		int k = an; an = bn; bn = k;
	}
	u64 c = 0;
	for (int i = 0; i < an; i++) {
		c += (u64)a[i] + (i < bn ? b[i] : 0);
		r[i] = (u32)c;
		c >>= 32;
	}
	r[an] = (u32)c;
	return mag_norm(r, an + 1);
}

/* a >= b */
static int mag_sub(u32 *r, const u32 *a, int an, const u32 *b, int bn)
{
	int64_t c = 0;
	for (int i = 0; i < an; i++) {
		c += (int64_t)a[i] - (i < bn ? b[i] : 0);
		r[i] = (u32)c;
		c >>= 32;
	}
	return mag_norm(r, an);
}

/* r有an+bn位, 不能与a、b重叠 */
static void mag_mul_school(u32 *r, const u32 *a, int an, const u32 *b, int bn)
{
	mzero(r, (size_t)(an + bn) * 4);
	for (int i = 0; i < an; i++) {
		u64 c = 0, x = a[i];
		if (x == 0)
			continue;
		for (int j = 0; j < bn; j++) {
			c += x * b[j] + r[i + j];
			r[i + j] = (u32)c;
			c >>= 32;
		}
		r[i + bn] = (u32)c;
	}
}

#define KARATSUBA 48

/* 长度相同的两个数: Karatsuba, 用3次一半长度的乘法代替4次 */
static void mag_mul_kar(u32 *r, const u32 *a, const u32 *b, int n)
{
	if (n < KARATSUBA) {
		mag_mul_school(r, a, n, b, n);
		return;
	}
	int h = n / 2, m = n - h;   // 低h位, 高m位 (m >= h)
	u32 *t = mag_new(6 * (size_t)m + 8);
	u32 *sa = t, *sb = t + m + 1, *p = t + 2 * m + 2;
	mag_mul_kar(r, a, b, h);
	mag_mul_kar(r + 2 * h, a + h, b + h, m);
	mzero(sa, (size_t)(2 * m + 2) * 4);
	mag_add(sa, a + h, m, a, h);
	mag_add(sb, b + h, m, b, h);
	mag_mul_kar(p, sa, sb, m + 1); // (a0+a1)(b0+b1)
	int pn = 2 * (m + 1);
	mag_sub(p, p, pn, r, 2 * h);
	mag_sub(p, p, pn, r + 2 * h, 2 * m);
	u64 c = 0;
	for (int i = 0; i < 2 * n - h; i++) {
		c += (u64)r[h + i] + (i < pn ? p[i] : 0);
		r[h + i] = (u32)c;
		c >>= 32;
	}
}

static int mag_mul(u32 *r, const u32 *a, int an, const u32 *b, int bn)
{
	if (an < bn) {
		const u32 *t = a; a = b; b = t;
		int k = an; an = bn; bn = k;
	}
	if (bn < KARATSUBA) {
		mag_mul_school(r, a, an, b, bn);
	} else {
		/* 把长的一个切成bn长的段 */
		mzero(r, (size_t)(an + bn) * 4);
		u32 *t = mag_new(2 * (size_t)bn), *seg = mag_new(bn);
		for (int i = 0; i < an; i += bn) {
			int k = an - i < bn ? an - i : bn;
			mzero(seg, (size_t)bn * 4);
			mcopy(seg, a + i, (size_t)k * 4);
			mag_mul_kar(t, seg, b, bn);
			u64 c = 0;
			for (int j = 0; j < an + bn - i; j++) {
				c += (u64)r[i + j] + (j < 2 * bn ? t[j] : 0);
				r[i + j] = (u32)c;
				c >>= 32;
				if (j >= 2 * bn && c == 0)
					break;
			}
		}
	}
	return mag_norm(r, an + bn);
}

/* 除以一个32位数, 返回余数; q可以与a相同 */
static u32 mag_div1(u32 *q, const u32 *a, int an, u32 b)
{
	u64 r = 0;
	for (int i = an - 1; i >= 0; i--) {
		r = r << 32 | a[i];
		q[i] = (u32)(r / b);
		r %= b;
	}
	return (u32)r;
}

static int clz32(u32 x)
{
	int n = 0;
	if (!(x & 0xffff0000)) n += 16, x <<= 16;
	if (!(x & 0xff000000)) n += 8, x <<= 8;
	if (!(x & 0xf0000000)) n += 4, x <<= 4;
	if (!(x & 0xc0000000)) n += 2, x <<= 2;
	if (!(x & 0x80000000)) n += 1;
	return n;
}

static int mag_bits(const u32 *d, int n) { return n == 0 ? 0 : n * 32 - clz32(d[n - 1]); }

static int mag_shl(u32 *r, const u32 *a, int an, int64_t s) // r有an+s/32+1位
{
	int w = (int)(s / 32), b = (int)(s % 32);
	r[an + w] = 0;
	for (int i = an - 1; i >= 0; i--) {
		u64 x = (u64)a[i] << b;
		r[i + w + 1] |= (u32)(x >> 32);
		r[i + w] = (u32)x;
	}
	for (int i = 0; i < w; i++)
		r[i] = 0;
	return mag_norm(r, an + w + 1);
}

/* a / b: 商放入*q, 余数放入*r (都新申请); 返回商的长度, 余数长度放入*rn */
static int mag_divmod(const u32 *a, int an, const u32 *b, int bn, u32 **q, u32 **r, int *rn)
{
	if (mag_cmp(a, an, b, bn) < 0) {
		*q = mag_new(1);
		*r = mag_new(an);
		mcopy(*r, a, (size_t)an * 4);
		*rn = an;
		return 0;
	}
	*q = mag_new(an - bn + 1);
	if (bn == 1) {
		*r = mag_new(1);
		(*r)[0] = mag_div1(*q, a, an, b[0]);
		*rn = mag_norm(*r, 1);
		return mag_norm(*q, an);
	}
	/* 算法D: 先让除数的最高位为1, 这样用最高两位估计的商最多差2 */
	int s = clz32(b[bn - 1]);
	u32 *u = mag_new(an + 1), *v = mag_new(bn + 1);
	mzero(u, (size_t)(an + 2) * 4);
	mag_shl(u, a, an, s);
	mag_shl(v, b, bn, s);
	for (int j = an - bn; j >= 0; j--) {
		u64 num = (u64)u[j + bn] << 32 | u[j + bn - 1];
		u64 qh = num / v[bn - 1], rh = num % v[bn - 1];
		while (qh >> 32 || qh * v[bn - 2] > (rh << 32 | u[j + bn - 2])) {
			qh--;
			rh += v[bn - 1];
			if (rh >> 32)
				break;
		}
		int64_t borrow = 0;
		u64 carry = 0;
		for (int i = 0; i < bn; i++) {
			carry += qh * v[i];
			borrow += (int64_t)u[i + j] - (u32)carry;
			u[i + j] = (u32)borrow;
			borrow >>= 32;
			carry >>= 32;
		}
		borrow += (int64_t)u[j + bn] - (int64_t)carry;
		u[j + bn] = (u32)borrow;
		if (borrow < 0) { // 估计大了1: 加回来
			qh--;
			u64 c = 0;
			for (int i = 0; i < bn; i++) {
				c += (u64)u[i + j] + v[i];
				u[i + j] = (u32)c;
				c >>= 32;
			}
			u[j + bn] += (u32)c;
		}
		(*q)[j] = (u32)qh;
	}
	if (s)
		for (int i = 0; i < bn; i++)
			u[i] = u[i] >> s | u[i + 1] << (32 - s);
	*r = u;
	*rn = mag_norm(u, bn);
	return mag_norm(*q, an - bn + 1);
}

/* ---------------- Val与绝对值之间 ---------------- */

typedef struct Num { bool neg; int n; const u32 *d; u32 tmp[2]; } Num;

static void load(Num *x, Val v)
{
	if (IS_SM(v)) {
		int64_t i = SMV(v);
		u64 u = i < 0 ? -(u64)i : (u64)i;
		x->neg = i < 0;
		x->tmp[0] = (u32)u;
		x->tmp[1] = (u32)(u >> 32);
		x->d = x->tmp;
		x->n = mag_norm(x->tmp, 2);
	} else {
		Int *o = AS(Int, v);
		x->neg = o->neg;
		x->n = o->n;
		x->d = o->d;
	}
}

static Val store(bool neg, const u32 *d, int n)
{
	n = mag_norm(d, n);
	if (n <= 2) {
		u64 u = n == 0 ? 0 : n == 1 ? d[0] : (u64)d[1] << 32 | d[0];
		if (u <= (u64)SM_MAX || (neg && u == (u64)SM_MAX + 1))
			return SM(neg ? -(int64_t)u : (int64_t)u);
	}
	Int *o = gc_atomic(sizeof(Int) + (size_t)n * 4);
	o->o.type = &t_int;
	o->o.dict = NULL;
	o->neg = neg;
	o->n = n;
	mcopy(o->d, d, (size_t)n * 4);
	return (Val)o;
}

Val mk_int(int64_t v)
{
	if (v >= SM_MIN && v <= SM_MAX)
		return SM(v);
	u64 u = v < 0 ? -(u64)v : (u64)v;
	u32 d[2] = {(u32)u, (u32)(u >> 32)};
	return store(v < 0, d, 2);
}

/* 布尔值参与运算时当作0和1 */
static Val norm(Val v)
{
	return v == True ? SM(1) : v == False ? SM(0) : v;
}

bool int_fits(Val v, int64_t *out)
{
	v = norm(v);
	if (IS_SM(v)) {
		*out = SMV(v);
		return true;
	}
	Int *o = AS(Int, v);
	if (o->n > 2)
		return false;
	u64 u = (u64)o->d[1] << 32 | o->d[0];
	if (u > (u64)INT64_MAX + o->neg)
		return false;
	*out = o->neg ? (int64_t)-u : (int64_t)u;
	return true;
}

int64_t int_val(Val v, const char *what)
{
	int64_t i;
	if (!IS(v, K_INT) && !IS(v, K_BOOL))
		raise(&e_TypeError, "'%s' object cannot be interpreted as an integer", type_name(v));
	if (!int_fits(v, &i))
		raise(&e_OverflowError, "%s too large", what);
	return i;
}

static Val add_signed(Val a, Val b, bool negb)
{
	Num x, y;
	load(&x, a);
	load(&y, b);
	y.neg ^= negb;
	u32 *r = mag_new((x.n > y.n ? x.n : y.n) + 1);
	if (x.neg == y.neg)
		return store(x.neg, r, mag_add(r, x.d, x.n, y.d, y.n));
	int c = mag_cmp(x.d, x.n, y.d, y.n);
	if (c == 0)
		return SM(0);
	if (c > 0)
		return store(x.neg, r, mag_sub(r, x.d, x.n, y.d, y.n));
	return store(y.neg, r, mag_sub(r, y.d, y.n, x.d, x.n));
}

Val int_add(Val a, Val b)
{
	a = norm(a), b = norm(b);
	if (IS_SM(a) && IS_SM(b))
		return mk_int(SMV(a) + SMV(b)); // 两个63位数的和不会超出64位
	return add_signed(a, b, false);
}

Val int_sub(Val a, Val b)
{
	a = norm(a), b = norm(b);
	if (IS_SM(a) && IS_SM(b))
		return mk_int(SMV(a) - SMV(b));
	return add_signed(a, b, true);
}

Val int_neg(Val a) { return int_sub(SM(0), a); }

Val int_mul(Val a, Val b)
{
	a = norm(a), b = norm(b);
	int64_t r;
	if (IS_SM(a) && IS_SM(b) && !__builtin_mul_overflow(SMV(a), SMV(b), &r))
		return mk_int(r);
	Num x, y;
	load(&x, a);
	load(&y, b);
	if (x.n == 0 || y.n == 0)
		return SM(0);
	u32 *m = mag_new(x.n + y.n);
	return store(x.neg != y.neg, m, mag_mul(m, x.d, x.n, y.d, y.n));
}

void int_divmod(Val a, Val b, Val *q, Val *r)
{
	a = norm(a), b = norm(b);
	if (b == SM(0))
		raise(&e_ZeroDivisionError, "integer division or modulo by zero");
	if (IS_SM(a) && IS_SM(b)) {
		int64_t x = SMV(a), y = SMV(b), qq = x / y, rr = x % y;
		if (rr != 0 && (rr < 0) != (y < 0))
			qq--, rr += y;
		*q = mk_int(qq);
		*r = mk_int(rr);
		return;
	}
	Num x, y;
	load(&x, a);
	load(&y, b);
	u32 *qd, *rd;
	int rn, qn = mag_divmod(x.d, x.n, y.d, y.n, &qd, &rd, &rn);
	*q = store(x.neg != y.neg, qd, qn);
	*r = store(x.neg, rd, rn);
	if (rn != 0 && x.neg != y.neg) { // 向负无穷取整
		*q = int_sub(*q, SM(1));
		*r = int_add(*r, b);
	}
}

Val int_pow(Val a, Val b, Val mod)
{
	Num e;
	Val r = SM(1), q;
	a = norm(a), b = norm(b);
	if (mod) {
		mod = norm(mod);
		int_divmod(a, mod, &q, &a);
		int_divmod(SM(1), mod, &q, &r);
	}
	load(&e, b);
	if (!mod && e.n > 1 && a != SM(0) && a != SM(1) && a != SM(-1))
		raise(&e_OverflowError, "exponent too large");
	for (int i = mag_bits(e.d, e.n) - 1; i >= 0; i--) {
		r = int_mul(r, r);
		if (mod)
			int_divmod(r, mod, &q, &r);
		if (e.d[i / 32] >> (i % 32) & 1) {
			r = int_mul(r, a);
			if (mod)
				int_divmod(r, mod, &q, &r);
		}
	}
	return r;
}

/* 按位运算的语义是无限长的补码: 负数先转换成补码, 算完再转回来 */
Val int_bits(char op, Val a, Val b)
{
	a = norm(a), b = norm(b);
	if (IS_SM(a) && IS_SM(b)) {
		int64_t x = SMV(a), y = SMV(b);
		return SM(op == '&' ? (x & y) : op == '|' ? (x | y) : (x ^ y));
	}
	Num x, y;
	load(&x, a);
	load(&y, b);
	int n = (x.n > y.n ? x.n : y.n) + 1;
	u32 *r = mag_new(n);
	u64 cx = x.neg, cy = y.neg;
	for (int i = 0; i < n; i++) {
		u32 p = i < x.n ? x.d[i] : 0, q = i < y.n ? y.d[i] : 0;
		if (x.neg)
			cx += (u32)~p, p = (u32)cx, cx >>= 32;
		if (y.neg)
			cy += (u32)~q, q = (u32)cy, cy >>= 32;
		r[i] = op == '&' ? (p & q) : op == '|' ? (p | q) : (p ^ q);
	}
	bool rneg = r[n - 1] >> 31;
	if (rneg) {
		u64 c = 1;
		for (int i = 0; i < n; i++)
			c += (u32)~r[i], r[i] = (u32)c, c >>= 32;
	}
	return store(rneg, r, n);
}

Val int_shift(Val a, Val nv, bool left)
{
	a = norm(a), nv = norm(nv);
	if (int_sign(nv) < 0)
		raise(&e_ValueError, "negative shift count");
	int64_t s;
	if (a == SM(0))
		return a;
	if (!int_fits(nv, &s) || s > (int64_t)1 << 32) {
		if (left)
			raise(&e_OverflowError, "shift count too large");
		return int_sign(a) < 0 ? SM(-1) : SM(0);
	}
	if (!left) {
		if (IS_SM(a))
			return SM(SMV(a) >> (s > 63 ? 63 : s));
		Num x;
		load(&x, a);
		int w = (int)(s / 32), b = (int)(s % 32);
		if (w >= x.n)
			return x.neg ? SM(-1) : SM(0);
		u32 *r = mag_new(x.n - w + 1);
		for (int i = w; i < x.n; i++)
			r[i - w] = x.d[i] >> b | (b && i + 1 < x.n ? x.d[i + 1] << (32 - b) : 0);
		Val v = store(x.neg, r, x.n - w);
		if (x.neg) { // 向负无穷取整: 移出去的位不全为0时再减1
			bool lost = b && (x.d[w] & ((1u << b) - 1));
			for (int i = 0; i < w; i++)
				lost |= x.d[i] != 0;
			if (lost)
				v = int_sub(v, SM(1));
		}
		return v;
	}
	Num x;
	load(&x, a);
	u32 *r = mag_new(x.n + s / 32 + 1);
	return store(x.neg, r, mag_shl(r, x.d, x.n, s));
}

int int_sign(Val a)
{
	a = norm(a);
	if (IS_SM(a))
		return (SMV(a) > 0) - (SMV(a) < 0);
	return AS(Int, a)->neg ? -1 : 1;
}

int int_cmp(Val a, Val b)
{
	a = norm(a), b = norm(b);
	if (IS_SM(a) && IS_SM(b))
		return ((int64_t)a > (int64_t)b) - ((int64_t)a < (int64_t)b);
	Num x, y;
	load(&x, a);
	load(&y, b);
	if (x.neg != y.neg)
		return x.neg ? -1 : 1;
	int c = mag_cmp(x.d, x.n, y.d, y.n);
	return x.neg ? -c : c;
}

int64_t int_bitlen(Val a)
{
	Num x;
	load(&x, norm(a));
	return mag_bits(x.d, x.n);
}

/* 相等的整数与浮点数哈希必须相同 (字典的键), 所以按 模2^61-1 的余数计算, float的哈希用同样的规则 */
#define HASH_P ((1ull << 61) - 1)
uint64_t int_hash(Val a)
{
	Num x;
	load(&x, norm(a));
	u64 h = 0;
	for (int i = x.n - 1; i >= 0; i--) {
		h = (h << 32 & HASH_P) | h >> 29; // h * 2^32 mod 2^61-1 就是循环左移
		h += x.d[i];
		if (h >= HASH_P)
			h -= HASH_P;
	}
	h = x.neg ? -h : h;
	return h == (u64)-1 ? (u64)-2 : h; // 与CPython相同: -1留作出错标志
}

/* ---------------- 整数与字符串 ---------------- */

static const char DIGITS[] = "0123456789abcdefghijklmnopqrstuvwxyz";

Val int_str(Val v, int base)
{
	Num x;
	load(&x, norm(v));
	/* 每次除以base的最大幂 (不超过32位), 得到若干位 */
	u32 big = base;
	int per = 1;
	while ((u64)big * base <= 0xffffffffu)
		big *= base, per++;
	size_t cap = (size_t)x.n * 32 / (base >= 8 ? 3 : 1) + 4;
	char *buf = gc_atomic(cap), *p = buf + cap;
	u32 *t = mag_new(x.n);
	mcopy(t, x.d, (size_t)x.n * 4);
	int n = x.n;
	if (n == 0)
		*--p = '0';
	while (n > 0) {
		u32 r = mag_div1(t, t, n, big);
		n = mag_norm(t, n);
		for (int i = 0; i < per && (n > 0 || r > 0); i++, r /= base)
			*--p = DIGITS[r % base];
	}
	if (x.neg)
		*--p = '-';
	return mk_strn(p, buf + cap - p);
}

Val int_parse(const char *s, size_t len, int base, bool *ok)
{
	const char *e = s + len;
	*ok = false;
	while (s < e && (*s == ' ' || (*s >= 9 && *s <= 13)))
		s++;
	while (e > s && (e[-1] == ' ' || (e[-1] >= 9 && e[-1] <= 13)))
		e--;
	bool neg = false;
	if (s < e && (*s == '+' || *s == '-'))
		neg = *s++ == '-';
	if (e - s > 2 && s[0] == '0') {
		char c = s[1] | 32;
		int b = c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 0;
		if (b && (base == 0 || base == b)) {
			base = b;
			s += 2;
			if (*s == '_')
				s++;
		}
	}
	if (base == 0) {
		base = 10;
		if (e - s > 1 && s[0] == '0') { // 不允许 0123 这样的写法, 除非全是0
			for (const char *q = s; q < e; q++)
				if (*q != '0' && *q != '_')
					return 0;
		}
	}
	if (s == e)
		return 0;
	u32 *d = mag_new((e - s) / 5 + 2);
	int n = 0;
	bool sep = true;
	for (; s < e; s++) {
		if (*s == '_') {
			if (sep)
				return 0;
			sep = true;
			continue;
		}
		sep = false;
		int c = *s >= '0' && *s <= '9' ? *s - '0' : (*s | 32) >= 'a' && (*s | 32) <= 'z' ? (*s | 32) - 'a' + 10 : 99;
		if (c >= base)
			return 0;
		u64 carry = c;
		for (int i = 0; i < n; i++) {
			carry += (u64)d[i] * base;
			d[i] = (u32)carry;
			carry >>= 32;
		}
		if (carry)
			d[n++] = (u32)carry;
	}
	if (sep)
		return 0;
	*ok = true;
	return store(neg, d, n);
}

/* ---------------- 大整数的商 -> 最近的double ---------------- */

/* num / den (都大于0), 正确舍入 (四舍六入五成双), 包括非规格化数; 太大返回无穷 */
static double ratio(const u32 *num, int nn, const u32 *den, int dn)
{
	/* 移位使商恰好有64或65位 */
	int s = 65 - (mag_bits(num, nn) - mag_bits(den, dn));
	u32 *t = mag_new(s > 0 ? nn + s / 32 + 1 : dn + (-s) / 32 + 1);
	if (s > 0)
		nn = mag_shl(t, num, nn, s), num = t;
	else if (s < 0)
		dn = mag_shl(t, den, dn, -s), den = t;
	u32 *q, *r;
	int rn, qn = mag_divmod(num, nn, den, dn, &q, &r, &rn);
	bool sticky = rn != 0;
	u64 m = (u64)q[1] << 32 | q[0];
	int e = -s; // 值 = m * 2^e
	if (qn > 2) { // 商有65或66位
		int k = mag_bits(q, qn) - 64;
		sticky |= (m & ((1ull << k) - 1)) != 0;
		m = m >> k | (u64)q[2] << (64 - k);
		e += k;
	}
	while (!(m >> 63))
		m <<= 1, e--;
	/* m在[2^63, 2^64)中, 值 = m * 2^e; 保留53位, 指数太小时保留得更少 */
	int drop = 11;
	if (e + 11 < -1074)
		drop = -1074 - e;
	if (drop > 64)
		return 0;
	u64 kept = drop == 64 ? 0 : m >> drop;
	u64 rest = drop == 64 ? m : m << (64 - drop);
	u64 half = 1ull << 63;
	if (rest > half || (rest == half && (sticky || (kept & 1))))
		kept++;
	return f_ldexp((double)kept, e + drop); // kept不超过53位, 转换与缩放都是精确的
}

double int_double(Val v)
{
	v = norm(v);
	if (IS_SM(v))
		return (double)SMV(v);
	Num x;
	load(&x, v);
	u32 one = 1;
	double d = mag_bits(x.d, x.n) > 1100 ? 1e308 * 10 : ratio(x.d, x.n, &one, 1);
	if (is_inf(d))
		raise(&e_OverflowError, "int too large to convert to float");
	return x.neg ? -d : d;
}

Val int_truediv(Val a, Val b)
{
	a = norm(a), b = norm(b);
	if (b == SM(0))
		raise(&e_ZeroDivisionError, "division by zero");
	if (a == SM(0))
		return mk_float(int_sign(b) < 0 ? -0.0 : 0.0);
	int64_t lim = (int64_t)1 << 53;
	if (IS_SM(a) && IS_SM(b) && SMV(a) <= lim && SMV(a) >= -lim && SMV(b) <= lim && SMV(b) >= -lim)
		return mk_float((double)SMV(a) / (double)SMV(b));
	Num x, y;
	load(&x, a);
	load(&y, b);
	double d = ratio(x.d, x.n, y.d, y.n);
	if (is_inf(d))
		raise(&e_OverflowError, "integer division result too large for a float");
	return mk_float(x.neg != y.neg ? -d : d);
}

/* |d| = m * 2^e, m是整数 */
static u64 split(double d, int *e)
{
	u64 b = dbits(d);
	int x = (int)(b >> 52 & 0x7ff);
	u64 m = b & ((1ull << 52) - 1);
	if (x)
		m |= 1ull << 52;
	else
		x = 1;
	*e = x - 1075;
	return m;
}

Val int_from_double(double d)
{
	if (is_nan(d))
		raise(&e_ValueError, "cannot convert float NaN to integer");
	if (is_inf(d))
		raise(&e_OverflowError, "cannot convert float infinity to integer");
	if (d > -4e18 && d < 4e18)
		return mk_int((int64_t)d);
	int e;
	u64 m = split(d, &e);
	Val v = int_shift(mk_int((int64_t)m), SM(e), true);
	return d < 0 ? int_neg(v) : v;
}

int float_cmp_int(double d, Val i)
{
	if (is_nan(d))
		return 2;
	if (is_inf(d))
		return d > 0 ? 1 : -1;
	double t = f_trunc(d);
	int c = int_cmp(int_from_double(t), i);
	return c ? c : (d > t) - (d < t);
}

/* ---------------- double -> 十进制数字 ---------------- */

static int mag_pow10(u32 **out, int n) // 10^n
{
	Val v = int_pow(SM(10), SM(n), 0);
	Num x;
	load(&x, v);
	*out = mag_new(x.n);
	mcopy(*out, x.d, (size_t)x.n * 4);
	return x.n;
}

/*
	把 |d| 四舍五入到小数点后第place位 (place可以是负数), 返回得到的整数 round(|d| * 10^place)
	精确计算, 恰好一半时取偶数
*/
static Val scaled(double d, int place)
{
	int e;
	u64 m = split(d, &e);
	u32 md[2] = {(u32)m, (u32)(m >> 32)};
	const u32 *num = md;
	int nn = mag_norm(md, 2), dn = 1;
	u32 one = 1, *p, *t;
	const u32 *den = &one;
	if (nn == 0)
		return SM(0);
	if (place != 0) {
		int pn = mag_pow10(&p, place > 0 ? place : -place);
		if (place > 0) {
			t = mag_new(nn + pn);
			nn = mag_mul(t, num, nn, p, pn);
			num = t;
		} else {
			den = p, dn = pn;
		}
	}
	t = mag_new((e > 0 ? nn : dn) + (e > 0 ? e : -e) / 32 + 1);
	if (e > 0)
		nn = mag_shl(t, num, nn, e), num = t;
	else if (e < 0)
		dn = mag_shl(t, den, dn, -e), den = t;
	u32 *q, *r;
	int rn, qn = mag_divmod(num, nn, den, dn, &q, &r, &rn);
	u32 *twice = mag_new(rn + 1);
	int tn = mag_shl(twice, r, rn, 1);
	int c = mag_cmp(twice, tn, den, dn);
	Val v = store(false, q, qn);
	if (c > 0 || (c == 0 && qn > 0 && (q[0] & 1)))
		v = int_add(v, SM(1));
	return v;
}

/* d的前n位有效数字 (正确舍入), 放入out (n个字符); 返回十进制指数: 值约等于 d.ddd * 10^指数 */
static int digits(double d, int n, char *out)
{
	/* 先用位数估计 floor(log10(d)), 可能小1, 根据结果的位数修正 */
	int e;
	u64 m = split(d, &e);
	u32 md[2] = {(u32)m, (u32)(m >> 32)};
	int bits = mag_bits(md, mag_norm(md, 2)) + e - 1;
	int x = (int)f_floor(bits * 0.30102999566398114);
	for (;; x++) {
		Str *s = AS(Str, int_str(scaled(d, n - 1 - x), 10));
		if ((int)s->len == n) {
			mcopy(out, s->s, n);
			return x;
		}
	}
}

/* n位数字out与指数exp10表示的数读回来是不是a */
static bool restores(const char *out, int n, int exp10, double a)
{
	char t[32];
	mcopy(t, out, n);
	int k = n, x = exp10 - n + 1;
	t[k++] = 'e';
	if (x < 0)
		t[k++] = '-', x = -x;
	t[k++] = '0' + x / 100, t[k++] = '0' + x / 10 % 10, t[k++] = '0' + x % 10;
	bool ok;
	return float_parse(t, k, &ok) == a;
}

/* 把n位数字加1; 全是9时返回false */
static bool next_up(char *out, int n)
{
	while (n > 0 && out[n - 1] == '9')
		out[--n] = '0';
	if (n == 0)
		return false;
	out[n - 1]++;
	return true;
}

/* 最短的能还原成d的十进制数字; 返回位数 */
static int shortest(double d, char *out, int *exp10)
{
	double a = f_fabs(d);
	for (int n = a < 1e-300 ? 1 : 15; n <= 17; n++) { // 非规格化数的有效位数更少, 从1位开始试
		*exp10 = digits(d, n, out);
		if (n < 17 && !restores(out, n, *exp10, a)) {
			/* a是2的幂时, 它上方的间隔是下方的两倍: 最接近的n位数可能不行, 而稍大的一个可以 */
			if (!next_up(out, n) || !restores(out, n, *exp10, a))
				continue;
		}
		/* 15位以内的十进制数互不相同, 所以去掉末尾的0之后就是最短的 */
		while (n > 1 && out[n - 1] == '0')
			n--;
		return n;
	}
	return 17;
}

static void put_exp(Buf *b, int e)
{
	buf_putc(b, 'e');
	buf_putc(b, e < 0 ? '-' : '+');
	if (e < 0)
		e = -e;
	if (e >= 100)
		buf_putc(b, '0' + e / 100);
	buf_putc(b, '0' + e / 10 % 10);
	buf_putc(b, '0' + e % 10);
}

/* 把n位数字写成定点形式, 小数点在第point位之后 */
static void put_fixed(Buf *b, const char *dig, int n, int point)
{
	if (point <= 0) {
		buf_puts(b, "0.");
		buf_fill(b, '0', -point);
		buf_put(b, dig, n);
	} else if (n <= point) {
		buf_put(b, dig, n);
		buf_fill(b, '0', point - n);
	} else {
		buf_put(b, dig, point);
		buf_putc(b, '.');
		buf_put(b, dig + point, n - point);
	}
}

void float_format(Buf *b, double d, char type, int prec, bool alt)
{
	if (is_nan(d)) {
		buf_puts(b, "nan");
		return;
	}
	if (dbits(d) >> 63)
		buf_putc(b, '-');
	if (is_inf(d)) {
		buf_puts(b, "inf");
		return;
	}
	if (type == 'f') {
		Str *s = AS(Str, int_str(scaled(d, prec), 10));
		int n = s->len;
		if (n <= prec) {
			buf_puts(b, "0");
			if (prec > 0)
				buf_putc(b, '.');
			buf_fill(b, '0', prec - n);
			buf_put(b, s->s, n);
		} else {
			buf_put(b, s->s, n - prec);
			if (prec > 0 || alt)
				buf_putc(b, '.');
			buf_put(b, s->s + n - prec, prec);
		}
		return;
	}
	int n, e = 0;
	char small[24], *dig = small;
	if (type == 'r') {
		n = d == 0 ? (small[0] = '0', 1) : shortest(d, small, &e);
		if (e >= -4 && e < 16) {
			put_fixed(b, dig, n, e + 1);
			if (n <= e + 1)
				buf_puts(b, ".0");
		} else {
			buf_putc(b, dig[0]);
			if (n > 1)
				buf_putc(b, '.');
			buf_put(b, dig + 1, n - 1);
			put_exp(b, e);
		}
		return;
	}
	n = type == 'e' ? prec + 1 : prec ? prec : 1;
	dig = gc_atomic(n + 1);
	if (d == 0)
		for (int i = 0; i < n; i++)
			dig[i] = '0';
	else
		e = digits(d, n, dig);
	if (type == 'e') {
		buf_putc(b, dig[0]);
		if (n > 1 || alt)
			buf_putc(b, '.');
		buf_put(b, dig + 1, n - 1);
		put_exp(b, e);
		return;
	}
	/* g: 指数合适时用定点形式, 去掉末尾的0 */
	int p = n;
	if (!alt)
		while (n > 1 && dig[n - 1] == '0')
			n--;
	if (e >= -4 && e < p) {
		put_fixed(b, dig, n, e + 1);
		if (alt && n <= e + 1)
			buf_putc(b, '.');
	} else {
		buf_putc(b, dig[0]);
		if (n > 1 || alt)
			buf_putc(b, '.');
		buf_put(b, dig + 1, n - 1);
		put_exp(b, e);
	}
}

Val float_repr(double d)
{
	Buf b = {0};
	float_format(&b, d, 'r', 0, false);
	return buf_val(&b);
}

/* ---------------- 十进制 -> double ---------------- */

static bool word(const char *s, size_t n, const char *w)
{
	if (slen(w) != n)
		return false;
	for (size_t i = 0; i < n; i++)
		if ((s[i] | 32) != w[i])
			return false;
	return true;
}

double float_parse(const char *s, size_t n, bool *ok)
{
	static const double p10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
		1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
	const char *e = s + n;
	*ok = false;
	while (s < e && (*s == ' ' || (*s >= 9 && *s <= 13)))
		s++;
	while (e > s && (e[-1] == ' ' || (e[-1] >= 9 && e[-1] <= 13)))
		e--;
	bool neg = false;
	if (s < e && (*s == '+' || *s == '-'))
		neg = *s++ == '-';
	double inf = 1e308 * 10;
	if (word(s, e - s, "inf") || word(s, e - s, "infinity")) {
		*ok = true;
		return neg ? -inf : inf;
	}
	if (word(s, e - s, "nan")) {
		*ok = true;
		return dfrom(0x7ff8000000000000ull);
	}
	/* 收集有效数字; 超过800位的部分只需要知道是否全为0 */
	char *dig = gc_atomic(e - s + 2);
	int nd = 0, any = 0;
	int64_t point = 0; // 小数点后的位数
	bool dot = false, prev = false;
	for (; s < e; s++) {
		if (*s == '_' && prev && s + 1 < e && s[1] >= '0' && s[1] <= '9')
			continue;
		if (*s == '.' && !dot) {
			dot = true;
			prev = false;
			continue;
		}
		if (*s < '0' || *s > '9')
			break;
		prev = true;
		any = 1;
		if (nd > 0 || *s != '0')
			dig[nd++] = *s;
		point += dot;
	}
	if (!any)
		return 0;
	int64_t x = 0;
	if (s < e && (*s | 32) == 'e') {
		s++;
		bool xneg = false;
		if (s < e && (*s == '+' || *s == '-'))
			xneg = *s++ == '-';
		if (s == e)
			return 0;
		for (; s < e && ((*s >= '0' && *s <= '9') || *s == '_'); s++)
			if (*s != '_' && x < 1000000)
				x = x * 10 + (*s - '0');
		if (xneg)
			x = -x;
	}
	if (s != e)
		return 0;
	*ok = true;
	x -= point; // 值 = dig * 10^x
	while (nd > 0 && dig[nd - 1] == '0')
		nd--, x++;
	if (nd == 0)
		return neg ? -0.0 : 0.0;
	if (nd > 800) {
		dig[800] = '1'; // 后面还有非0的数字: 只影响恰好一半时的舍入
		x += nd - 801;
		nd = 801;
	}
	if (nd + x > 310)
		return neg ? -inf : inf;
	if (nd + x < -330)
		return neg ? -0.0 : 0.0;
	double r;
	bool dummy;
	Val m = int_parse(dig, nd, 10, &dummy);
	if (nd <= 15 && x >= -22 && x <= 22) { // 两个数都能精确表示, 一次运算只舍入一次
		r = (double)SMV(m);
		r = x < 0 ? r / p10[-x] : r * p10[x];
	} else {
		Num a;
		load(&a, m);
		u32 *p, one = 1;
		int pn = mag_pow10(&p, x < 0 ? (int)-x : (int)x);
		if (x < 0) {
			r = ratio(a.d, a.n, p, pn);
		} else {
			u32 *t = mag_new(a.n + pn);
			r = ratio(t, mag_mul(t, a.d, a.n, p, pn), &one, 1);
		}
	}
	return neg ? -r : r;
}
