#include "mod.h"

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

	buf_head_active.next = buf_head_active.prev = &buf_head_active;
	buf_head_inactive.next = buf_head_inactive.prev = &buf_head_inactive;

	/* 依次头插, 最终链表顺序(head->next起)是 N-1, ..., 1, 0, 所以buffer 0最先被取走 */
	for (int i = 0; i < N_BUFFER; i++) {
		buffer_node_t *node = &buf_cache[i];
		node->buf.block_num = BLOCK_NUM_UNUSED;
		node->buf.ref = 0;
		node->buf.data = NULL;
		node->buf.disk = false;
		sleeplock_init(&node->buf.slk, "buffer");
		node->next = node->prev = NULL;
		insert_node(node, false, true);
	}
}

/* 磁盘读取: block -> buf */
static void buffer_read(buffer_t *buf)
{
	assert(sleeplock_holding(&buf->slk), "buffer_read: lock not held");
	virtio_disk_rw(buf, false);
}

/* 磁盘写入: buf -> block */
void buffer_write(buffer_t *buf)
{
	assert(sleeplock_holding(&buf->slk), "buffer_write: lock not held");
	virtio_disk_rw(buf, true);
}

/* 从buf_cache中获取一个buf */
buffer_t* buffer_get(uint32 block_num)
{
	buffer_node_t *node;

	assert(block_num != BLOCK_NUM_UNUSED, "buffer_get: invalid block_num");

	spinlock_acquire(&lk_buf_cache);

	/* 1. 在活跃链表中查找 */
	for (node = buf_head_active.next; node != &buf_head_active; node = node->next)
		if (node->buf.block_num == block_num)
			goto hit;

	/* 2. 在不活跃链表中查找 (物理页还在, 数据仍然有效) */
	for (node = buf_head_inactive.next; node != &buf_head_inactive; node = node->next)
		if (node->buf.block_num == block_num)
			goto hit;

	/* 3. 缓存失败: 回收最不活跃的buffer */
	node = buf_head_inactive.prev;
	if (node == &buf_head_inactive)
		panic("buffer_get: no free buffer");
	node->buf.block_num = block_num;
	node->buf.ref = 1;
	insert_node(node, true, false);

	/*
		必须在放开lk_buf_cache之前拿到睡眠锁, 否则别的进程可能命中这个buffer,
		抢先上锁后读到尚未载入的数据
		ref原本为0, 锁一定空闲, 这里不会睡眠
	*/
	sleeplock_acquire(&node->buf.slk);
	spinlock_release(&lk_buf_cache);

	if (node->buf.data == NULL)
		node->buf.data = pmem_alloc(false);
	buffer_read(&node->buf);
	return &node->buf;

hit:
	node->buf.ref++;
	insert_node(node, true, true);
	spinlock_release(&lk_buf_cache);

	sleeplock_acquire(&node->buf.slk);
	return &node->buf;
}

/* 向buf_cache归还一个buf */
void buffer_put(buffer_t *buf)
{
	/* buf是buffer_node_t的第一个成员 */
	buffer_node_t *node = (buffer_node_t *)buf;

	assert(sleeplock_holding(&buf->slk), "buffer_put: lock not held");
	sleeplock_release(&buf->slk);

	spinlock_acquire(&lk_buf_cache);
	assert(buf->ref > 0, "buffer_put: ref == 0");
	if (--buf->ref == 0)
		insert_node(node, false, true);
	spinlock_release(&lk_buf_cache);
}

/*
	从后向前遍历非活跃链表, 尝试释放buffer_count个buffer持有的物理内存(data)
	返回成功释放资源的buffer数量
*/
uint32 buffer_freemem(uint32 buffer_count)
{
	uint32 freed = 0;
	buffer_node_t *node;

	spinlock_acquire(&lk_buf_cache);
	for (node = buf_head_inactive.prev;
		 node != &buf_head_inactive && freed < buffer_count; node = node->prev) {
		if (node->buf.data == NULL)
			continue;
		pmem_free((uint64)node->buf.data, false);
		node->buf.data = NULL;
		/* 数据没了, 绑定关系也要解除, 否则之后会错误命中 */
		node->buf.block_num = BLOCK_NUM_UNUSED;
		freed++;
	}
	spinlock_release(&lk_buf_cache);

	return freed;
}

/* 检查addr是否是一个被当前进程持有的buffer (用于校验用户传回的地址) */
bool buffer_is_held(uint64 addr)
{
	uint64 base = (uint64)buf_cache;

	if (addr < base || addr >= base + sizeof(buf_cache) ||
		(addr - base) % sizeof(buffer_node_t) != 0)
		return false;

	return sleeplock_holding(&((buffer_t *)addr)->slk);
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
