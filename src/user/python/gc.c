/*
 * 来源: 本项目原创，拓展十六（Python 解释器）。GPL v2。
 * 参考: 保守式标记-清除是公开的通用算法 (Boehm 与 Weiser, 1988)。
 */
/*
	内存管理: 保守式标记-清除

	堆是一段连续的地址, 分成64KB的块。一个块只放一种大小的单元; 大于8KB的对象独占若干个连续的块。
	"保守式": 扫描C栈和对象内容时, 只要一个字的值落在某个正在使用的单元里, 就认为它是指针。
	所以C代码里可以随意用局部变量保存对象, 不需要登记, 也没有引用计数; 代价是偶尔有垃圾因为
	数值碰巧像地址而晚一点回收。
	单元分两种: 普通的 (内容要扫描) 和原子的 (字符串、数字, 不含指针, 不扫描)。
*/
#include "py.h"

#define CHUNK 65536ul
#define MAX_CHUNKS 4096        // 最多256MB
#define NCLASS 15
#define MAX_SMALL 8192

static const uint16_t class_size[NCLASS] = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 1024, 2048, 3072, 4096, 8192};

enum { FREE, SMALL, BIG, BIGCONT }; // 块的用途; BIGCONT: 大对象的后续部分

typedef struct Chunk {
	uint8_t use, atomic, bigmark;
	uint16_t cls;
	uint32_t nchunk;           // BIG: 占几个块; BIGCONT: 距离第一个块多远
	uint32_t bump;             // SMALL: 还没有用过的部分从这里开始
	uint64_t *mark, *used;     // 位图, 每个单元一位
} Chunk;

typedef struct Free { struct Free *next; } Free;

static char *heap;
static size_t heap_chunks, top_chunk; // 总块数; 用过的最高位置
static Chunk chunks[MAX_CHUNKS];
static uint64_t *bitmaps;             // 每块两个位图, 各CHUNK/16位
#define MAP_WORDS (CHUNK / 16 / 64)

static Free *free_list[2][NCLASS];
static int bump_chunk[2][NCLASS];     // 正在切分的块 + 1
static struct { char *p; size_t n; } roots[128];
static int nroot;
static char *stack_base;
static size_t allocated, threshold = 8 << 20, live;
unsigned gc_count;

#define NSTACK 32768
static char *mark_stack[NSTACK];
static int mark_sp;
static bool mark_overflow;

/* 分配与标记是最热的路径, 用表代替查找与除法 (gc_init填写) */
static uint8_t small_class[MAX_SMALL / 16 + 1]; // (n+15)/16 -> 档次
static uint32_t inverse[NCLASS];                // 2^32/单元大小 (向上取整)

static inline int class_of(size_t n) { return small_class[(n + 15) / 16]; }

/* 块内偏移off处是第几个单元: 等于off / class_size[cls] (off < 64K时没有误差) */
static inline size_t cell_index(size_t off, int cls) { return off * inverse[cls] >> 32; }

void gc_init(void *base)
{
	stack_base = base;
	for (int i = 0, c = 0; i <= MAX_SMALL / 16; i++) {
		while (class_size[c] < i * 16)
			c++;
		small_class[i] = c;
	}
	for (int c = 0; c < NCLASS; c++)
		inverse[c] = (uint32_t)(((1ull << 32) + class_size[c] - 1) / class_size[c]);
	for (heap_chunks = MAX_CHUNKS; heap_chunks >= 64; heap_chunks = heap_chunks * 3 / 4) {
		size_t maps = heap_chunks * MAP_WORDS * 8 * 2;
		char *p = os_heap(heap_chunks * CHUNK + maps + CHUNK);
		if (p) {
			heap = (char *)(((uintptr_t)p + CHUNK - 1) & ~(CHUNK - 1));
			bitmaps = (uint64_t *)(heap + heap_chunks * CHUNK);
			return;
		}
	}
	os_abort("not enough memory");
}

void gc_root(void *p, size_t n)
{
	roots[nroot].p = p;
	roots[nroot++].n = n;
}

size_t gc_live(void) { return live; }

/* 找n个连续的空闲块, 没有返回-1 */
static int find_chunks(size_t n)
{
	static size_t hint;
	if (hint > top_chunk)
		hint = 0;
	for (int pass = 0; pass < 2; pass++) {
		size_t run = 0, i = pass == 0 ? hint : 0, end = pass == 0 ? heap_chunks : top_chunk;
		for (; i < end; i++) {
			run = chunks[i].use == FREE ? run + 1 : 0;
			if (run == n) {
				hint = i + 1;
				if (i + 1 > top_chunk)
					top_chunk = i + 1;
				return (int)(i + 1 - n);
			}
		}
	}
	return -1;
}

static int need_chunks(size_t n)
{
	int c = find_chunks(n);
	if (c >= 0)
		return c;
	gc_collect();
	c = find_chunks(n);
	if (c >= 0)
		return c;
	static bool nested;
	if (nested)
		os_abort("out of memory");
	nested = true;           // 创建异常对象也需要内存: 再失败就只能退出
	Val e = mk_exc(&e_MemoryError, mk_tuple(0));
	nested = false;
	throw(e);
}

static void *alloc(size_t n, int atomic)
{
	if (n == 0)
		n = 1;
	allocated += n;
	if (allocated > threshold)
		gc_collect();

	if (n > MAX_SMALL) {
		if (n > heap_chunks * CHUNK)
			raise(&e_MemoryError, "object too large");
		size_t k = (n + CHUNK - 1) / CHUNK;
		int c = need_chunks(k);
		for (size_t i = 0; i < k; i++) {
			chunks[c + i].use = i == 0 ? BIG : BIGCONT;
			chunks[c + i].nchunk = i == 0 ? k : i;
		}
		chunks[c].atomic = atomic;
		chunks[c].bigmark = 0;
		return heap + c * CHUNK;
	}

	int cls = class_of(n);
	size_t size = class_size[cls];
	Free *f = free_list[atomic][cls];
	char *p;
	int c;
	if (f) {
		free_list[atomic][cls] = f->next;
		p = (char *)f;
		c = (p - heap) / CHUNK;
	} else {
		c = bump_chunk[atomic][cls] - 1;
		if (c < 0 || chunks[c].bump + size > CHUNK) {
			c = need_chunks(1);
			if (free_list[atomic][cls]) { // need_chunks里做了一次回收
				return alloc(n, atomic);
			}
			Chunk *ch = &chunks[c];
			ch->use = SMALL;
			ch->atomic = atomic;
			ch->cls = cls;
			ch->bump = 0;
			ch->mark = bitmaps + c * MAP_WORDS * 2;
			ch->used = ch->mark + MAP_WORDS;
			mzero(ch->mark, MAP_WORDS * 16);
			bump_chunk[atomic][cls] = c + 1;
		}
		p = heap + c * CHUNK + chunks[c].bump;
		chunks[c].bump += size;
	}
	size_t i = cell_index(p - (heap + c * CHUNK), cls);
	chunks[c].used[i / 64] |= 1ull << (i % 64);
	return p;
}

void *gc_atomic(size_t n)
{
	return alloc(n, 1);
}

void *gc_alloc(size_t n)
{
	void *p = alloc(n, 0);
	mzero(p, n <= MAX_SMALL ? class_size[class_of(n ? n : 1)] : n);
	return p;
}

/* ---------------- 标记 ---------------- */

/* 如果v指向一个正在使用、还没有标记的单元, 标记它; 内容需要扫描时压入标记栈 */
static void mark_word(uintptr_t v)
{
	if (v - (uintptr_t)heap >= top_chunk * CHUNK)
		return;
	size_t c = (v - (uintptr_t)heap) / CHUNK;
	Chunk *ch = &chunks[c];
	char *p;
	if (ch->use == SMALL) {
		size_t size = class_size[ch->cls], i = cell_index(v & (CHUNK - 1), ch->cls);
		uint64_t bit = 1ull << (i % 64);
		if (i >= CHUNK / size || !(ch->used[i / 64] & bit) || (ch->mark[i / 64] & bit))
			return;
		ch->mark[i / 64] |= bit;
		p = heap + c * CHUNK + i * size;
	} else if (ch->use == BIG || ch->use == BIGCONT) {
		if (ch->use == BIGCONT)
			c -= ch->nchunk, ch = &chunks[c];
		if (ch->bigmark)
			return;
		ch->bigmark = 1;
		p = heap + c * CHUNK;
	} else {
		return;
	}
	if (ch->atomic)
		return;
	if (mark_sp < NSTACK)
		mark_stack[mark_sp++] = p;
	else
		mark_overflow = true;
}

static void scan(char *p, size_t n)
{
	for (uintptr_t *q = (uintptr_t *)p, *end = (uintptr_t *)(p + n); q + 1 <= end; q++)
		mark_word(*q);
}

static void scan_cell(char *p)
{
	Chunk *ch = &chunks[(p - heap) / CHUNK];
	scan(p, ch->use == SMALL ? class_size[ch->cls] : ch->nchunk * CHUNK);
}

static void drain(void)
{
	for (;;) {
		while (mark_sp > 0)
			scan_cell(mark_stack[--mark_sp]);
		if (!mark_overflow)
			return;
		/* 标记栈溢出过: 重新扫描所有已标记的单元, 直到没有遗漏 */
		mark_overflow = false;
		for (size_t c = 0; c < top_chunk; c++) {
			Chunk *ch = &chunks[c];
			if (ch->atomic || (ch->use != SMALL && ch->use != BIG))
				continue;
			if (ch->use == BIG) {
				if (ch->bigmark)
					scan_cell(heap + c * CHUNK);
				continue;
			}
			size_t size = class_size[ch->cls];
			for (size_t i = 0; i < CHUNK / size; i++)
				if (ch->mark[i / 64] >> (i % 64) & 1)
					scan_cell(heap + c * CHUNK + i * size);
			while (mark_sp > 0)
				scan_cell(mark_stack[--mark_sp]);
		}
	}
}

static __attribute__((noinline)) void mark_stack_area(void)
{
	__builtin_unwind_init(); // 把被调用者保存寄存器都存到栈上, 这样只扫描栈就够了
	char *sp = __builtin_frame_address(0);
	sp = (char *)((uintptr_t)sp & ~7ul) - 256;
	scan(sp, stack_base - sp);
}

/* ---------------- 回收 ---------------- */

static void sweep(void)
{
	mzero(free_list, sizeof(free_list));
	live = 0;
	for (size_t c = 0; c < top_chunk; c++) {
		Chunk *ch = &chunks[c];
		if (ch->use == BIG) {
			size_t k = ch->nchunk;
			if (ch->bigmark) {
				ch->bigmark = 0;
				live += k * CHUNK;
			} else {
				for (size_t i = 0; i < k; i++)
					chunks[c + i].use = FREE;
			}
			c += k - 1;
		} else if (ch->use == SMALL) {
			size_t size = class_size[ch->cls], n = ch->bump / size, used = 0;
			for (size_t w = 0; w < MAP_WORDS; w++) {
				ch->used[w] = ch->mark[w];
				ch->mark[w] = 0;
				used += __builtin_popcountll(ch->used[w]) ;
			}
			if (used == 0) { // 整块归还, 可以改作其他大小
				ch->use = FREE;
				if (bump_chunk[ch->atomic][ch->cls] == (int)c + 1)
					bump_chunk[ch->atomic][ch->cls] = 0;
				continue;
			}
			live += used * size;
			Free **list = &free_list[ch->atomic][ch->cls];
			for (size_t i = n; i-- > 0;) {
				if (ch->used[i / 64] >> (i % 64) & 1)
					continue;
				Free *f = (Free *)(heap + c * CHUNK + i * size);
				f->next = *list;
				*list = f;
			}
		}
	}
	while (top_chunk > 0 && chunks[top_chunk - 1].use == FREE)
		top_chunk--;
}

void gc_collect(void)
{
	gc_count++;
	for (int i = 0; i < nroot; i++)
		scan(roots[i].p, roots[i].n);
	scan(G.fbase, G.ftop - G.fbase); // 正在使用的栈帧
	mark_stack_area();
	drain();
	sweep();
	allocated = 0;
	threshold = live > (8 << 20) ? live : 8 << 20;
}

/* RISC-V的基本指令集没有popcount, GCC会调用libgcc的函数, 而用户程序不链接libgcc */
#ifndef PY_HOST
int __popcountdi2(uint64_t x)
{
	x -= x >> 1 & 0x5555555555555555ull;
	x = (x & 0x3333333333333333ull) + (x >> 2 & 0x3333333333333333ull);
	x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
	return (int)(x * 0x0101010101010101ull >> 56);
}
#endif
