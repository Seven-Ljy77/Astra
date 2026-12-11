/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * util.c: 编译器内部用的基础设施 (内存、字符串、缓冲区、哈希表、格式化输出)
 * 不依赖任何C库, Astra版和宿主机版共用
 */
#include "gcc.h"

bool opt_verbose;

/* ---------------- 内存: 从平台层成块地取, 只分配不释放 ---------------- */

static char *arena_ptr;
static size_t arena_left;

void *xalloc(size_t n)
{
	n = (n + 15) & ~(size_t)15;
	if (n > arena_left) {
		size_t chunk = n > (1 << 20) ? n : (1 << 20);
		arena_ptr = os_alloc(chunk);
		if (arena_ptr == NULL)
			fatal("out of memory");
		arena_left = chunk;
	}
	void *p = arena_ptr;
	arena_ptr += n;
	arena_left -= n;
	mzero(p, n);
	return p;
}

char *xstrndup(const char *s, size_t n)
{
	char *p = xalloc(n + 1);
	mcopy(p, s, n);
	p[n] = '\0';
	return p;
}

char *xstrdup(const char *s)
{
	return xstrndup(s, slen(s));
}

/* ---------------- 字符串与内存 ---------------- */

size_t slen(const char *s)
{
	size_t n = 0;
	while (s[n])
		n++;
	return n;
}

bool seq(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

bool sneq(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (a[i] != b[i])
			return false;
		if (a[i] == '\0')
			return true;
	}
	return true;
}

bool starts_with(const char *s, const char *prefix)
{
	return sneq(s, prefix, slen(prefix));
}

bool ends_with(const char *s, const char *suffix)
{
	size_t a = slen(s), b = slen(suffix);
	return a >= b && seq(s + a - b, suffix);
}

char *schr(const char *s, int c)
{
	for (; *s; s++)
		if (*s == c)
			return (char *)s;
	return c == 0 ? (char *)s : NULL;
}

char *srchr(const char *s, int c)
{
	char *last = NULL;
	for (; *s; s++)
		if (*s == c)
			last = (char *)s;
	return last;
}

void mcopy(void *dst, const void *src, size_t n)
{
	char *d = dst;
	const char *s = src;
	while (n--)
		*d++ = *s++;
}

void mzero(void *dst, size_t n)
{
	char *d = dst;
	while (n--)
		*d++ = 0;
}

int mcmp(const void *a, const void *b, size_t n)
{
	const unsigned char *x = a, *y = b;
	for (size_t i = 0; i < n; i++)
		if (x[i] != y[i])
			return x[i] - y[i];
	return 0;
}

/* ---------------- 缓冲区 ---------------- */

static void buf_reserve(Buf *b, size_t extra)
{
	if (b->len + extra <= b->cap)
		return;
	size_t cap = b->cap ? b->cap : 256;
	while (cap < b->len + extra)
		cap *= 2;
	char *p = xalloc(cap);
	if (b->len)
		mcopy(p, b->data, b->len);
	b->data = p;
	b->cap = cap;
}

void buf_putc(Buf *b, char c)
{
	buf_reserve(b, 1);
	b->data[b->len++] = c;
}

void buf_write(Buf *b, const void *p, size_t n)
{
	buf_reserve(b, n);
	mcopy(b->data + b->len, p, n);
	b->len += n;
}

void buf_puts(Buf *b, const char *s)
{
	buf_write(b, s, slen(s));
}

void buf_align(Buf *b, size_t align, char fill)
{
	while (b->len % align)
		buf_putc(b, fill);
}

/*
	简化的printf格式化, 支持:
	%d %i %u %x %X %o %c %s %p %%, 长度修饰 l ll z, 宽度、'-'左对齐、'0'补零, %.*s
*/
void buf_vprintf(Buf *b, const char *fmt, va_list ap)
{
	for (const char *p = fmt; *p; p++) {
		if (*p != '%') {
			buf_putc(b, *p);
			continue;
		}
		p++;
		bool left = false, zero = false;
		for (;; p++) {
			if (*p == '-')
				left = true;
			else if (*p == '0')
				zero = true;
			else
				break;
		}
		int width = 0, prec = -1;
		if (*p == '*') {
			width = va_arg(ap, int);
			p++;
		}
		while (*p >= '0' && *p <= '9')
			width = width * 10 + (*p++ - '0');
		if (*p == '.') {
			p++;
			prec = 0;
			if (*p == '*') {
				prec = va_arg(ap, int);
				p++;
			}
			while (*p >= '0' && *p <= '9')
				prec = prec * 10 + (*p++ - '0');
		}
		int lng = 0;
		while (*p == 'l' || *p == 'z') {
			lng++;
			p++;
		}

		char tmp[32];
		char *s = tmp;
		int n = 0;
		switch (*p) {
		case 'd':
		case 'i':
		case 'u':
		case 'x':
		case 'X':
		case 'o':
		case 'p': {
			unsigned long long v;
			bool neg = false;
			if (*p == 'p') {
				v = (uintptr_t)va_arg(ap, void *);
			} else if (*p == 'd' || *p == 'i') {
				long long sv = lng ? va_arg(ap, long long) : va_arg(ap, int);
				if (sv < 0) {
					neg = true;
					v = -(unsigned long long)sv;
				} else {
					v = sv;
				}
			} else {
				v = lng ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned int);
			}
			int base = (*p == 'x' || *p == 'X' || *p == 'p') ? 16 : *p == 'o' ? 8 : 10;
			const char *digits = *p == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
			char rev[24];
			int k = 0;
			do {
				rev[k++] = digits[v % base];
				v /= base;
			} while (v);
			if (neg)
				tmp[n++] = '-';
			if (*p == 'p') {
				tmp[n++] = '0';
				tmp[n++] = 'x';
			}
			while (k)
				tmp[n++] = rev[--k];
			break;
		}
		case 'c':
			tmp[n++] = (char)va_arg(ap, int);
			break;
		case 's':
			s = va_arg(ap, char *);
			if (s == NULL)
				s = "(null)";
			n = (int)slen(s);
			if (prec >= 0 && prec < n)
				n = prec;
			break;
		case '%':
			tmp[n++] = '%';
			break;
		default:
			tmp[n++] = '%';
			tmp[n++] = *p;
			break;
		}
		int pad = width > n ? width - n : 0;
		if (!left) {
			if (zero && s == tmp && n > 0 && tmp[0] == '-') {
				buf_putc(b, '-');
				s++;
				n--;
			}
			while (pad-- > 0)
				buf_putc(b, zero ? '0' : ' ');
		}
		buf_write(b, s, n);
		if (left)
			while (pad-- > 0)
				buf_putc(b, ' ');
	}
}

void buf_printf(Buf *b, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	buf_vprintf(b, fmt, ap);
	va_end(ap);
}

char *format(const char *fmt, ...)
{
	Buf b = {0};
	va_list ap;
	va_start(ap, fmt);
	buf_vprintf(&b, fmt, ap);
	va_end(ap);
	buf_putc(&b, '\0');
	return b.data;
}

/* ---------------- 指针数组 ---------------- */

void vec_push(Vec *v, void *p)
{
	if (v->len == v->cap) {
		int cap = v->cap ? v->cap * 2 : 16;
		void **d = xalloc(sizeof(void *) * cap);
		if (v->len)
			mcopy(d, v->data, sizeof(void *) * v->len);
		v->data = d;
		v->cap = cap;
	}
	v->data[v->len++] = p;
}

/* ---------------- 哈希表 (开放定址, 删除用墓碑标记) ---------------- */

#define TOMBSTONE ((void *)-1)

static uint64_t fnv_hash(const char *s, int len)
{
	uint64_t h = 0xcbf29ce484222325ull;
	for (int i = 0; i < len; i++) {
		h *= 0x100000001b3ull;
		h ^= (unsigned char)s[i];
	}
	return h;
}

static bool match(HashEntry *e, const char *key, int keylen)
{
	return e->key && e->key != TOMBSTONE && e->keylen == keylen && mcmp(e->key, key, keylen) == 0;
}

static void rehash(HashMap *m)
{
	int nkeys = 0;
	for (int i = 0; i < m->capacity; i++)
		if (m->buckets[i].key && m->buckets[i].key != TOMBSTONE)
			nkeys++;
	int cap = m->capacity;
	while ((nkeys * 100) / cap >= 50)
		cap *= 2;
	HashMap m2 = {xalloc(sizeof(HashEntry) * cap), cap, 0};
	for (int i = 0; i < m->capacity; i++) {
		HashEntry *e = &m->buckets[i];
		if (e->key && e->key != TOMBSTONE)
			hashmap_put2(&m2, e->key, e->keylen, e->val);
	}
	*m = m2;
}

static HashEntry *get_entry(HashMap *m, const char *key, int keylen)
{
	if (!m->buckets)
		return NULL;
	uint64_t h = fnv_hash(key, keylen);
	for (int i = 0; i < m->capacity; i++) {
		HashEntry *e = &m->buckets[(h + i) % m->capacity];
		if (match(e, key, keylen))
			return e;
		if (e->key == NULL)
			return NULL;
	}
	return NULL;
}

static HashEntry *get_or_insert_entry(HashMap *m, const char *key, int keylen)
{
	if (!m->buckets) {
		m->buckets = xalloc(sizeof(HashEntry) * 16);
		m->capacity = 16;
	} else if ((m->used * 100) / m->capacity >= 70) {
		rehash(m);
	}
	uint64_t h = fnv_hash(key, keylen);
	for (int i = 0; i < m->capacity; i++) {
		HashEntry *e = &m->buckets[(h + i) % m->capacity];
		if (match(e, key, keylen))
			return e;
		if (e->key == TOMBSTONE) {
			e->key = (char *)key;
			e->keylen = keylen;
			return e;
		}
		if (e->key == NULL) {
			e->key = (char *)key;
			e->keylen = keylen;
			m->used++;
			return e;
		}
	}
	fatal("hashmap: internal error");
}

void *hashmap_get2(HashMap *m, const char *key, int keylen)
{
	HashEntry *e = get_entry(m, key, keylen);
	return e ? e->val : NULL;
}

void *hashmap_get(HashMap *m, const char *key)
{
	return hashmap_get2(m, key, (int)slen(key));
}

void hashmap_put2(HashMap *m, const char *key, int keylen, void *val)
{
	HashEntry *e = get_or_insert_entry(m, key, keylen);
	e->val = val;
}

void hashmap_put(HashMap *m, const char *key, void *val)
{
	hashmap_put2(m, key, (int)slen(key), val);
}

void hashmap_delete2(HashMap *m, const char *key, int keylen)
{
	HashEntry *e = get_entry(m, key, keylen);
	if (e)
		e->key = TOMBSTONE;
}

void hashmap_delete(HashMap *m, const char *key)
{
	hashmap_delete2(m, key, (int)slen(key));
}

/* ---------------- 输出与报错 ---------------- */

static void vout(int fd, const char *fmt, va_list ap)
{
	Buf b = {0};
	buf_vprintf(&b, fmt, ap);
	os_write(fd, b.data, b.len);
}

void eprintf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vout(2, fmt, ap);
	va_end(ap);
}

void oprintf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vout(1, fmt, ap);
	va_end(ap);
}

void fatal(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	eprintf("gcc: error: ");
	vout(2, fmt, ap);
	eprintf("\n");
	va_end(ap);
	os_exit(1);
}
