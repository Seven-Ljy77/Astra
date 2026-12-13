/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab7 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 * 框架中的文件名为 buf.c。
 */
#include "mod.h"

/* 缓冲区申请物理页时, 给内核其他用途(页表、trapframe等)保留的页面数 */
#define BUFFER_KERN_RESERVE 256

/*
	Astra拓展: 内核页到了保留线以后, 缓冲区向用户区借页, 进程需要内存时由pmem收回。
	给用户区留下BUFFER_USER_RESERVE个空闲页, 免得缓冲区把页借光、进程每次缺页都要先回收。
	对照实验: make run NO_BORROW=1 不借页
*/
#define BUFFER_USER_RESERVE 1024

static buffer_node_t buf_cache[N_BUFFER];
static buffer_node_t buf_head_active, buf_head_inactive;
static spinlock_t lk_buf_cache;

/*
	按block_num查找buffer的哈希表 (由lk_buf_cache保护)
	N_BUFFER可以很大(默认16384), 如果每次都遍历LRU链表来查找, 一次未命中要扫描所有节点, 文件系统会非常慢。
	LRU链表仍然负责决定"淘汰谁", 哈希表只负责"快速找到"。
	不变量: node在哈希表中 <=> node->buf.block_num != BLOCK_NUM_UNUSED
*/
static buffer_node_t *buf_hash[BUF_HASH_SIZE];

static void hash_insert(buffer_node_t *node)
{
	buffer_node_t **bucket = &buf_hash[node->buf.block_num % BUF_HASH_SIZE];
	node->hnext = *bucket;
	*bucket = node;
}

/* 让node离开哈希表, 并把它标记为未使用 */
static void hash_remove(buffer_node_t *node)
{
	if (node->buf.block_num == BLOCK_NUM_UNUSED)
		return;
	buffer_node_t **pp = &buf_hash[node->buf.block_num % BUF_HASH_SIZE];
	while (*pp != node)
		pp = &(*pp)->hnext;
	*pp = node->hnext;
	node->hnext = NULL;
	node->buf.block_num = BLOCK_NUM_UNUSED;
}

static buffer_node_t *hash_find(uint32 block_num)
{
	for (buffer_node_t *node = buf_hash[block_num % BUF_HASH_SIZE]; node != NULL; node = node->hnext) {
		if (node->buf.block_num == block_num)
			return node;
	}
	return NULL;
}

#ifndef LAB_SELFTEST
static uint32 buffer_reclaim(uint32 npages, bool in_kernel);
#endif

/* 给缓冲区申请一个数据页: 先用内核页, 到保留线以后借用户页; 都不行返回NULL */
static uint8 *data_alloc(void)
{
	uint8 *page = pmem_alloc_reserve(true, BUFFER_KERN_RESERVE);
#ifndef NO_BORROW
	if (page == NULL)
		page = pmem_cache_alloc(BUFFER_USER_RESERVE);
#endif
	return page;
}

static void data_free(uint8 *page)
{
	if (pmem_is_kernel_page((uint64)page))
		pmem_free((uint64)page, true);
	else
		pmem_cache_free((uint64)page);
}

/* 
	将一个节点拿出来并插入
	1. 活跃链表的头部 buf_head_active->next
	2. 活跃链表的尾部 buf_head_active->prev
	3. 不活跃链表的头部 buf_head_inactive->next
	4. 不活跃链表的尾部 buf_head_inactive->prev
*/
static void insert_node(buffer_node_t *node, bool insert_active, bool insert_next)
{
	/* 如果有需要, 让node先离开当前位置 */
	if (node->next != NULL && node->prev != NULL) {
		node->next->prev = node->prev;
		node->prev->next = node->next;
	}

	/* 选择目标双向循环链表 */
	buffer_node_t *head = &buf_head_inactive;
	if (insert_active)
		head = &buf_head_active;

	/* 然后将node插入head->next or head->prev */	
	if (insert_next) {
		node->next = head->next;
		node->next->prev = node;
		node->prev = head;
		head->next = node;
	} else {
		node->prev = head->prev;
		node->prev->next = node;
		node->next = head;
		head->prev = node;
	}
}

/* 
	buffer系统初始化：
	1. 初始化全局的lk_buf_cache + buf_head_active + buf_head_inactive
	2. 初始化buf_cache中的所有node, 并将他们放在不活跃链表中
*/
void buffer_init()
{
	spinlock_init(&lk_buf_cache, "buf_cache");

	/* 两条空链表: 头节点的next/prev都指向自己 */
	buf_head_active.next = &buf_head_active;
	buf_head_active.prev = &buf_head_active;
	buf_head_inactive.next = &buf_head_inactive;
	buf_head_inactive.prev = &buf_head_inactive;
	for (int i = 0; i < BUF_HASH_SIZE; i++)
		buf_hash[i] = NULL;

	/*
		依次把buf_cache[0..N-1]插入不活跃链表的head->next,
		于是buf_cache[0]位于链表尾部(最不活跃), 它会最先被buffer_get选中
	*/
	for (int i = 0; i < N_BUFFER; i++) {
		buffer_node_t *node = &buf_cache[i];
		node->next = NULL; /* 尚未在任何链表中 */
		node->prev = NULL;
		node->buf.block_num = BLOCK_NUM_UNUSED;
		node->hnext = NULL;
		node->buf.ref = 0;
		node->buf.data = NULL;
		node->buf.disk = false;
		sleeplock_init(&node->buf.slk, "buffer");
		insert_node(node, false, true);
	}
#ifndef LAB_SELFTEST
	/* 物理页耗尽时, 不活跃buffer持有的页面可以交还 (Astra拓展十, 见mem/pmem.c) */
	pmem_set_reclaim(buffer_reclaim);
#endif
}

/* 磁盘读取: block -> buf */
static void buffer_read(buffer_t *buf)
{
	assert(sleeplock_holding(&buf->slk), "buffer_read: buffer not locked");
	virtio_disk_rw(buf, false);
}

/* 磁盘写入: buf -> block */
void buffer_write(buffer_t *buf)
{
	assert(sleeplock_holding(&buf->slk), "buffer_write: buffer not locked");
	virtio_disk_rw(buf, true);
}

/*
	把一页数据写到指定的块, 不经过缓存 (日志使用: 写日志区时不需要把日志块也放进缓存)
	借用一个栈上的临时buffer_t把请求交给驱动; 驱动只用到block_num、data和disk
*/
void buffer_write_page(uint8 *data, uint32 block_num)
{
	buffer_t tmp;
	tmp.block_num = block_num;
	tmp.data = data;
	tmp.disk = false;
	virtio_disk_rw(&tmp, true);
}

/*
	钉住/解除钉住 (日志使用): 被事务修改过、还没写回磁盘的块必须留在缓存里。
	钉住就是多持有一个引用 (ref > 0 的buffer在活跃链表里, 不会被淘汰, 也不会被buffer_freemem回收)
*/
void buffer_pin(buffer_t *buf)
{
	spinlock_acquire(&lk_buf_cache);
	buf->ref++;
	spinlock_release(&lk_buf_cache);
}

void buffer_unpin(buffer_t *buf)
{
	spinlock_acquire(&lk_buf_cache);
	assert(buf->ref > 0, "buffer_unpin: ref underflow");
	buf->ref--;
	if (buf->ref == 0)
		insert_node((buffer_node_t *)buf, false, true);
	spinlock_release(&lk_buf_cache);
}

/*
	从buf_cache中获取一个buf
	read == false: 调用者马上要整块覆盖它(新分配的块), 缓存未命中时不必从磁盘读旧内容, 直接清零
*/
static buffer_t* buffer_get_internal(uint32 block_num, bool read)
{
	buffer_node_t *node;
	buffer_t *buf = NULL;

	spinlock_acquire(&lk_buf_cache);

	/* 1. 哈希表查找: 命中后(无论原来在哪条链表)移动到活跃链表的head->next */
	node = hash_find(block_num);
	if (node != NULL) {
		node->buf.ref++;
		insert_node(node, true, true);
		buf = &node->buf;
	}

	/* 命中: 放开全局锁, 再等待buffer自己的睡眠锁(可能正有人在读盘/用它) */
	if (buf != NULL) {
		spinlock_release(&lk_buf_cache);
		sleeplock_acquire(&buf->slk);
		return buf;
	}

	/* 3. 未命中: 征用最不活跃的buffer(不活跃链表的尾部) */
	node = buf_head_inactive.prev;
	assert(node != &buf_head_inactive, "buffer_get: no free buffer");
	buf = &node->buf;
	assert(buf->ref == 0, "buffer_get: victim in use");
	if (buf->data == NULL) {
		buf->data = data_alloc();
		if (buf->data == NULL) {
			/*
				内存紧张(缓冲区不能把页表、trapframe、进程需要的页全部吃光):
				从最不活跃的、占有物理页的buffer手里把页面抢过来
			*/
			buffer_node_t *donor = node->prev;
			while (donor != &buf_head_inactive && donor->buf.data == NULL)
				donor = donor->prev;
			if (donor != &buf_head_inactive) {
				buf->data = donor->buf.data;
				donor->buf.data = NULL;
				hash_remove(donor);
			} else {
				/* 缓冲区的页全部被回收走了, 文件系统仍要能工作: 动用保留的页 */
				buf->data = pmem_alloc_reserve(true, 1);
				if (buf->data == NULL)
					buf->data = pmem_cache_alloc(0);
				assert(buf->data != NULL, "buffer_get: out of memory");
			}
		}
	}
	hash_remove(node); /* 旧内容作废 */
	buf->block_num = block_num;
	hash_insert(node);
	buf->ref = 1;
	insert_node(node, true, false);

	/*
		ref == 0意味着没有任何人持有这个buffer的睡眠锁, 因此这里一定不会睡眠。
		在释放全局锁之前先把睡眠锁拿到手: 之后即使有别人命中这个buffer,
		也必须等到下面的磁盘读入完成才能拿到它, 不会读到未初始化的数据
	*/
	sleeplock_acquire(&buf->slk);
	spinlock_release(&lk_buf_cache);

	if (read)
		buffer_read(buf);
	else
		memset(buf->data, 0, BLOCK_SIZE);
	return buf;
}

buffer_t* buffer_get(uint32 block_num)
{
	return buffer_get_internal(block_num, true);
}

/* 获取一个内容全为0的buf, 用于刚分配的块 (不读磁盘) */
buffer_t* buffer_get_zeroed(uint32 block_num)
{
	buffer_t *buf = buffer_get_internal(block_num, false);
	memset(buf->data, 0, BLOCK_SIZE); /* 命中缓存时里面可能是这个块以前的内容 */
	return buf;
}

/* 向buf_cache归还一个buf */
void buffer_put(buffer_t *buf)
{
	assert(sleeplock_holding(&buf->slk), "buffer_put: buffer not locked");
	sleeplock_release(&buf->slk);

	buffer_node_t *node = (buffer_node_t *)buf; /* buf是buffer_node_t的第一个成员 */
	spinlock_acquire(&lk_buf_cache);
	assert(buf->ref > 0, "buffer_put: ref underflow");
	buf->ref--;
	if (buf->ref == 0)
		insert_node(node, false, true); /* 没人用了: 成为最活跃的不活跃buffer */
	spinlock_release(&lk_buf_cache);
}

/*
	从后向前遍历非活跃链表, 尝试释放count个buffer持有的物理内存(data); 只释放kernel/user指明的区域里的页
	返回成功释放资源的buffer数量
*/
static uint32 release_pages(uint32 count, bool kernel, bool user)
{
	uint32 freed = 0;

	spinlock_acquire(&lk_buf_cache);
	for (buffer_node_t *node = buf_head_inactive.prev;
	     node != &buf_head_inactive && freed < count; node = node->prev) {
		if (node->buf.data == NULL)
			continue;
		if (pmem_is_kernel_page((uint64)node->buf.data) ? !kernel : !user)
			continue;
		/* 物理页被收回后, 缓存的内容就不存在了, block_num也必须作废 */
		data_free(node->buf.data);
		node->buf.data = NULL;
		hash_remove(node);
		freed++;
	}
	spinlock_release(&lk_buf_cache);
	return freed;
}

#ifndef LAB_SELFTEST
/* pmem的回收函数: 哪个区域缺页就只交还哪个区域的页 */
static uint32 buffer_reclaim(uint32 npages, bool in_kernel)
{
	return release_pages(npages, in_kernel, !in_kernel);
}
#endif

/* 系统调用flush_buffer: 释放不活跃buffer持有的页, 不区分区域 */
uint32 buffer_freemem(uint32 buffer_count)
{
	return release_pages(buffer_count, true, true);
}

/*
	检查一个来自用户态的buffer句柄是否有效:
	1. 必须真的是buf_cache数组中的某个元素
	2. 当前进程必须持有它的睡眠锁 (即确实通过buffer_get拿到了它)
*/
bool buffer_check(buffer_t *buf)
{
	uint64 addr = (uint64)buf;
	uint64 begin = (uint64)&buf_cache[0];
	uint64 end = (uint64)&buf_cache[N_BUFFER];

	if (addr < begin || addr >= end || (addr - begin) % sizeof(buffer_node_t) != 0)
		return false;
	return sleeplock_holding(&buf->slk) && buf->data != NULL;
}

/* 输出buffer_cache的信息 (for test) */
void buffer_print_info()
{
	buffer_node_t *node;

	assert(N_BUFFER == N_BUFFER_TEST, "buffer_print_info: invalid N_BUFFER");

	spinlock_acquire(&lk_buf_cache);

	printf("buffer_cache information:\n");
	
	printf("1.active list:\n");
	for (node = buf_head_active.next; node != &buf_head_active; node = node->next) {
		printf("buffer %d(ref = %d): page(pa = %p) -> block[%d]\n",
			(int)(node - buf_cache), node->buf.ref, (uint64)node->buf.data, node->buf.block_num);
	}
	printf("over!\n");

	printf("2.inactive list:\n");
	for (node = buf_head_inactive.next; node != &buf_head_inactive; node = node->next) {
		printf("buffer %d(ref = %d): page(pa = %p) -> block[%d]\n",
			(int)(node - buf_cache), node->buf.ref, (uint64)node->buf.data, node->buf.block_num);
	}
	printf("over!\n");

	spinlock_release(&lk_buf_cache);
}
