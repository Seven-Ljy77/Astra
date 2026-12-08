#include "mod.h"

/* 缓冲区申请物理页时, 给内核其他用途(页表、trapframe等)保留的页面数 */
#define BUFFER_KERN_RESERVE 256

static buffer_node_t buf_cache[N_BUFFER];
static buffer_node_t buf_head_active, buf_head_inactive;
static spinlock_t lk_buf_cache;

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

	/*
		依次把buf_cache[0..N-1]插入不活跃链表的head->next,
		于是buf_cache[0]位于链表尾部(最不活跃), 它会最先被buffer_get选中
	*/
	for (int i = 0; i < N_BUFFER; i++) {
		buffer_node_t *node = &buf_cache[i];
		node->next = NULL; /* 尚未在任何链表中 */
		node->prev = NULL;
		node->buf.block_num = BLOCK_NUM_UNUSED;
		node->buf.ref = 0;
		node->buf.data = NULL;
		node->buf.disk = false;
		sleeplock_init(&node->buf.slk, "buffer");
		insert_node(node, false, true);
	}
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

/* 从buf_cache中获取一个buf */
buffer_t* buffer_get(uint32 block_num)
{
	buffer_node_t *node;
	buffer_t *buf = NULL;

	spinlock_acquire(&lk_buf_cache);

	/* 1. 活跃链表: 命中后移动到活跃链表的head->next */
	for (node = buf_head_active.next; node != &buf_head_active; node = node->next) {
		if (node->buf.block_num == block_num) {
			node->buf.ref++;
			insert_node(node, true, true);
			buf = &node->buf;
			break;
		}
	}

	/* 2. 不活跃链表: 命中后移动到活跃链表的head->next */
	if (buf == NULL) {
		for (node = buf_head_inactive.next; node != &buf_head_inactive; node = node->next) {
			if (node->buf.block_num == block_num) {
				node->buf.ref++;
				insert_node(node, true, true);
				buf = &node->buf;
				break;
			}
		}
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
		buf->data = pmem_alloc_reserve(true, BUFFER_KERN_RESERVE);
		if (buf->data == NULL) {
			/*
				内核物理页紧张(缓冲区不能把页表、trapframe需要的页全部吃光):
				从最不活跃的、占有物理页的buffer手里把页面抢过来
			*/
			buffer_node_t *donor = node->prev;
			while (donor != &buf_head_inactive && donor->buf.data == NULL)
				donor = donor->prev;
			assert(donor != &buf_head_inactive, "buffer_get: out of memory");
			buf->data = donor->buf.data;
			donor->buf.data = NULL;
			donor->buf.block_num = BLOCK_NUM_UNUSED;
		}
	}
	buf->block_num = block_num;
	buf->ref = 1;
	insert_node(node, true, false);

	/*
		ref == 0意味着没有任何人持有这个buffer的睡眠锁, 因此这里一定不会睡眠。
		在释放全局锁之前先把睡眠锁拿到手: 之后即使有别人命中这个buffer,
		也必须等到下面的磁盘读入完成才能拿到它, 不会读到未初始化的数据
	*/
	sleeplock_acquire(&buf->slk);
	spinlock_release(&lk_buf_cache);

	buffer_read(buf);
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
	从后向前遍历非活跃链表, 尝试释放buffer_count个buffer持有的物理内存(data)
	返回成功释放资源的buffer数量
*/
uint32 buffer_freemem(uint32 buffer_count)
{
	uint32 freed = 0;

	spinlock_acquire(&lk_buf_cache);
	for (buffer_node_t *node = buf_head_inactive.prev;
	     node != &buf_head_inactive && freed < buffer_count; node = node->prev) {
		if (node->buf.data == NULL)
			continue;
		/* 物理页被收回后, 缓存的内容就不存在了, block_num也必须作废 */
		pmem_free((uint64)node->buf.data, true);
		node->buf.data = NULL;
		node->buf.block_num = BLOCK_NUM_UNUSED;
		freed++;
	}
	spinlock_release(&lk_buf_cache);
	return freed;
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
