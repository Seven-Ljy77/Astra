#include "mod.h"

extern super_block_t sb;

/* 内存中的inode资源集合 */
static inode_t inode_cache[N_INODE];
static spinlock_t lk_inode_cache;

/* 一个索引块能存放的block序号数量 */
#define INDEX_PER_BLOCK (BLOCK_SIZE / sizeof(uint32))

/* inode_cache初始化 */
void inode_init()
{
	spinlock_init(&lk_inode_cache, "inode_cache");
	for (int i = 0; i < N_INODE; i++) {
		inode_cache[i].ref = 0;
		inode_cache[i].valid_info = false;
		sleeplock_init(&inode_cache[i].slk, "inode");
	}
} 

/*--------------------关于inode->index的增删查操作-----------------*/

/* 
	供free_data_blocks使用
	递归删除inode->index中的一个元素
	返回删除过程中是否遇到空的block_num (文件末尾)
*/
static bool __free_data_blocks(uint32 block_num, uint32 level)
{
	if (block_num == 0)
		return true;

	bool meet_empty = false;

	/* level > 0: 这是一个索引块, 先释放它指向的block */
	if (level > 0) {
		buffer_t *buf = buffer_get(block_num);
		uint32 *entry = (uint32 *)buf->data;
		for (uint32 i = 0; i < INDEX_PER_BLOCK && !meet_empty; i++)
			meet_empty = __free_data_blocks(entry[i], level - 1);
		buffer_put(buf);
	}

	/* 数据块和索引块本身都要释放 */
	bitmap_free_block(block_num);
	return meet_empty;
}

/* 
	释放inode管理的blocks
*/
static void free_data_blocks(uint32 *inode_index)
{
	unsigned int i;
	bool meet_empty = false;

	/* step-1: 释放直接映射的block */
	for (i = 0; i < INODE_INDEX_1; i++)
	{
		meet_empty = __free_data_blocks(inode_index[i], 0);
		if (meet_empty) return;
	}

	/* step-2: 释放一级间接映射的block */
	for (; i < INODE_INDEX_2; i++)
	{
		meet_empty = __free_data_blocks(inode_index[i], 1);
		if (meet_empty) return;
	}

	/* step-3: 释放二级间接映射的block */
	for (; i < INODE_INDEX_3; i++)
	{
		meet_empty = __free_data_blocks(inode_index[i], 2);
		if (meet_empty) return;		
	}

	panic("free_data_blocks: impossible!");
}

/* 申请一个data block, zero为true时清零 (索引块和目录块依赖"0代表空") */
static uint32 alloc_block(bool zero)
{
	uint32 block_num = bitmap_alloc_block();

	if (block_num != (uint32)-1 && zero) {
		buffer_t *buf = buffer_get(block_num);
		memset(buf->data, 0, BLOCK_SIZE);
		buffer_write(buf);
		buffer_put(buf);
	}
	return block_num;
}

/*
	沿着索引树查找第offset个data block, 路径上缺少的block顺便申请
	*slot是树根的block序号, level是树根之下的索引层数 (0代表*slot就是data block)
	成功返回data block的序号, 失败返回-1
*/
static uint32 walk_index(uint32 *slot, uint32 level, uint32 offset)
{
	if (*slot == 0) {
		uint32 block_num = alloc_block(level > 0);
		if (block_num == (uint32)-1)
			return -1;
		*slot = block_num;
	}
	if (level == 0)
		return *slot;

	/* span: 当前索引块的一个表项覆盖多少个data block */
	uint32 span = 1;
	for (uint32 i = 1; i < level; i++)
		span *= INDEX_PER_BLOCK;

	buffer_t *buf = buffer_get(*slot);
	uint32 *entry = (uint32 *)buf->data + offset / span;
	uint32 old = *entry;
	uint32 result = walk_index(entry, level - 1, offset % span);
	if (*entry != old)
		buffer_write(buf);
	buffer_put(buf);

	return result;
}

/*
	获取inode第logical_block_num个block的物理序号block_num
	调用者保证输入的logical_block_num只有两种情况:
	1. 属于已经分配的区域 (返回block_num)
	2. 将已经分配出去的区域往外扩展1个block (申请block并返回block_num) 
	成功返回block_num, 失败返回-1
*/
static uint32 locate_or_add_block(uint32 *inode_index, uint32 logical_block_num)
{
	uint32 num = logical_block_num;

	/* 直接映射 */
	if (num < INODE_BLOCK_INDEX_1)
		return walk_index(&inode_index[num], 0, 0);

	/* 一级间接映射 */
	if (num < INODE_BLOCK_INDEX_2) {
		num -= INODE_BLOCK_INDEX_1;
		return walk_index(&inode_index[INODE_INDEX_1 + num / INDEX_PER_BLOCK],
			1, num % INDEX_PER_BLOCK);
	}

	/* 二级间接映射 */
	if (num < INODE_BLOCK_INDEX_3)
		return walk_index(&inode_index[INODE_INDEX_2], 2, num - INODE_BLOCK_INDEX_2);

	return -1;
}

/*---------------------关于inode的管理: get dup lock unlock put----------------------*/

/* 
	磁盘里的inode <-> 内存里的inode
	调用者需要持有ip->slk并设置合理的inode_num
*/
void inode_rw(inode_t *ip, bool write)
{
	assert(sleeplock_holding(&ip->slk), "inode_rw: slk");
	assert(ip->inode_num < sb.total_inodes, "inode_rw: inode_num");

	buffer_t *buf = buffer_get(sb.inode_firstblock + ip->inode_num / INODE_PER_BLOCK);
	inode_disk_t *disk_inode = (inode_disk_t *)buf->data + ip->inode_num % INODE_PER_BLOCK;

	if (write) {
		memmove(disk_inode, &ip->disk_info, sizeof(inode_disk_t));
		buffer_write(buf);
	} else {
		memmove(&ip->disk_info, disk_inode, sizeof(inode_disk_t));
	}
	buffer_put(buf);
}

/*
	尝试在inode_cache里寻找是否存在目标inode
	如果不存在则申请一个空闲的inode
	如果没有空闲位置直接panic
	核心逻辑: ref++
*/
inode_t *inode_get(uint32 inode_num)
{
	inode_t *empty = NULL;

	spinlock_acquire(&lk_inode_cache);
	for (int i = 0; i < N_INODE; i++) {
		inode_t *ip = &inode_cache[i];
		/* 只有ref > 0的slot内容是可信的 */
		if (ip->ref > 0 && ip->inode_num == inode_num) {
			ip->ref++;
			spinlock_release(&lk_inode_cache);
			return ip;
		}
		if (empty == NULL && ip->ref == 0)
			empty = ip;
	}

	if (empty == NULL)
		panic("inode_get: no free inode");

	empty->inode_num = inode_num;
	empty->ref = 1;
	empty->valid_info = false; /* 磁盘内容推迟到inode_lock时读入 */
	spinlock_release(&lk_inode_cache);

	return empty;
}

/*
	在磁盘里创建1个新的inode
	1. 查询和修改inode_bitmap
	2. 填充inode_region对应位置的inode
	注意: 返回的inode未上锁
*/
inode_t *inode_create(uint16 type, uint16 major, uint16 minor)
{
	uint32 inode_num = bitmap_alloc_inode();
	if (inode_num == (uint32)-1)
		return NULL;

	inode_t *ip = inode_get(inode_num);

	sleeplock_acquire(&ip->slk);
	memset(&ip->disk_info, 0, sizeof(ip->disk_info));
	ip->disk_info.type = type;
	ip->disk_info.major = major;
	ip->disk_info.minor = minor;
	ip->disk_info.nlink = 1;
	ip->valid_info = true;
	inode_rw(ip, true);
	sleeplock_release(&ip->slk);

	return ip;
}

/*
	ip->ref++ with lock proctect
*/
inode_t* inode_dup(inode_t* ip)
{
	spinlock_acquire(&lk_inode_cache);
	assert(ip->ref > 0, "inode_dup: ref");
	ip->ref++;
	spinlock_release(&lk_inode_cache);
	return ip;
}

/*
	锁住inode
	如果inode->disk_info无效则更新一波
*/
void inode_lock(inode_t* ip)
{
	assert(ip != NULL && ip->ref > 0, "inode_lock: invalid inode");

	sleeplock_acquire(&ip->slk);
	if (!ip->valid_info) {
		inode_rw(ip, false);
		ip->valid_info = true;
	}
}

/*
	解锁inode
*/
void inode_unlock(inode_t *ip)
{
	assert(ip != NULL && sleeplock_holding(&ip->slk), "inode_unlock: slk");
	sleeplock_release(&ip->slk);
}

/*
	与inode_get相对应, 调用者释放inode资源
	如果达成某些条件, 可能触发彻底删除
*/
void inode_put(inode_t* ip)
{
	spinlock_acquire(&lk_inode_cache);
	assert(ip->ref > 0, "inode_put: ref");

	/* 最后一个使用者放手, 并且磁盘上已经没有目录项指向它: 彻底删除 */
	if (ip->ref == 1 && ip->valid_info && ip->disk_info.nlink == 0) {
		/* ref == 1 说明没有别人能持有slk, 这里不会睡眠 */
		sleeplock_acquire(&ip->slk);
		spinlock_release(&lk_inode_cache);

		inode_delete(ip);
		ip->valid_info = false;
		sleeplock_release(&ip->slk);

		spinlock_acquire(&lk_inode_cache);
	}

	ip->ref--;
	spinlock_release(&lk_inode_cache);
}

/*
	在磁盘里删除1个inode
	1. 修改inode_bitmap释放inode_region资源
	2. 修改block_bitmap释放block_region资源
	注意: 调用者需要持有ip->slk
*/
void inode_delete(inode_t *ip)
{
	assert(sleeplock_holding(&ip->slk), "inode_delete: slk");

	free_data_blocks(ip->disk_info.index);
	memset(&ip->disk_info, 0, sizeof(ip->disk_info));
	inode_rw(ip, true);

	/* bitmap最后释放, 避免这个序号在清理完成前就被别人申请走 */
	bitmap_free_inode(ip->inode_num);
}

/*----------------------基于inode的数据读写操作--------------------*/

/*
	基于inode的数据读取
	inode管理的数据空间逻辑上是一个连续的数组data
	需要拷贝data[offset,offset+len)到dst(用户态地址/内核态地址)
	返回读取的数据量(字节)
*/
uint32 inode_read_data(inode_t *ip, uint32 offset, uint32 len, void *dst, bool is_user_dst)
{
	assert(sleeplock_holding(&ip->slk), "inode_read_data: slk");

	if (offset >= ip->disk_info.size)
		return 0;
	len = MIN(len, ip->disk_info.size - offset);

	uint32 done = 0;
	while (done < len) {
		uint32 pos = offset + done;
		uint32 in_block = pos % BLOCK_SIZE;
		uint32 cut = MIN(len - done, BLOCK_SIZE - in_block);

		/* [0, size)没有空洞, 这里只会查到已经分配的block */
		uint32 block_num = locate_or_add_block(ip->disk_info.index, pos / BLOCK_SIZE);
		if (block_num == (uint32)-1)
			break;

		buffer_t *buf = buffer_get(block_num);
		if (is_user_dst)
			uvm_copyout(myproc()->pgtbl, (uint64)dst + done, (uint64)(buf->data + in_block), cut);
		else
			memmove((uint8 *)dst + done, buf->data + in_block, cut);
		buffer_put(buf);

		done += cut;
	}
	return done;
}

/*
	基于inode的数据写入
	inode管理的数据空间逻辑上是一个连续的数组data
	需要拷贝src(用户态地址/内核态地址)到data[offset,offset+len)
	返回写入的数据量(字节)
*/
uint32 inode_write_data(inode_t *ip, uint32 offset, uint32 len, void *src, bool is_user_src)
{
	assert(sleeplock_holding(&ip->slk), "inode_write_data: slk");

	/* 不允许制造空洞; 文件大小不能超过上限 */
	if (offset > ip->disk_info.size)
		return 0;
	len = MIN(len, INODE_MAX_SIZE - offset);

	uint32 done = 0;
	while (done < len) {
		uint32 pos = offset + done;
		uint32 in_block = pos % BLOCK_SIZE;
		uint32 cut = MIN(len - done, BLOCK_SIZE - in_block);

		uint32 block_num = locate_or_add_block(ip->disk_info.index, pos / BLOCK_SIZE);
		if (block_num == (uint32)-1)
			break;

		buffer_t *buf = buffer_get(block_num);
		if (is_user_src)
			uvm_copyin(myproc()->pgtbl, (uint64)(buf->data + in_block), (uint64)src + done, cut);
		else
			memmove(buf->data + in_block, (uint8 *)src + done, cut);
		buffer_write(buf);
		buffer_put(buf);

		done += cut;
	}

	/* size或index变化后写回inode; 中途失败时也可能新增了索引块 */
	if (offset + done > ip->disk_info.size)
		ip->disk_info.size = offset + done;
	inode_rw(ip, true);

	return done;
}

static char *inode_type_list[] = {"DATA", "DIR", "DEVICE"};

/* 输出inode信息(for debug) */
void inode_print(inode_t *ip, char* name)
{
	assert(sleeplock_holding(&ip->slk), "inode_print: slk");

	spinlock_acquire(&lk_inode_cache);

	printf("inode %s:\n", name);
	printf("ref = %d, inode_num = %d, valid_info = %d\n", ip->ref, ip->inode_num, ip->valid_info);
	printf("type = %s, major = %d, minor = %d, nlink = %d, size = %d\n", inode_type_list[ip->disk_info.type],
		ip->disk_info.major, ip->disk_info.minor, ip->disk_info.nlink, ip->disk_info.size);

	printf("index_list = [ ");
	for (int i = 0; i < INODE_INDEX_1; i++)
		printf("%d ", ip->disk_info.index[i]);
	printf("] [ ");
	for (int i = INODE_INDEX_1; i < INODE_INDEX_2; i++)
		printf("%d ", ip->disk_info.index[i]);
	printf("] [ ");
	for (int i = INODE_INDEX_2; i < INODE_INDEX_3; i++)
		printf("%d ", ip->disk_info.index[i]);
	printf("]\n\n");

	spinlock_release(&lk_inode_cache);
}
