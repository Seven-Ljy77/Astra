/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab8 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

extern super_block_t sb;

/* 内存中的inode资源集合 */
static inode_t inode_cache[N_INODE];
static spinlock_t lk_inode_cache;

/* 一个索引块(index_block)里能放多少个block序号 */
#define INDEX_PER_BLOCK (BLOCK_SIZE / sizeof(uint32))

/*
	申请一个data block并清零
	新block里可能残留着已经被释放的文件的旧数据:
	对于索引块, 旧数据会被误认为有效的block序号; 对于目录块, 旧数据会被误认为有效的目录项
	所以必须清零。返回block序号, 磁盘已满返回-1
*/
static uint32 alloc_zeroed_block()
{
	uint32 block_num = bitmap_alloc_block();
	if (block_num == (uint32)-1)
		return block_num;

	buffer_t *buf = buffer_get_zeroed(block_num); /* 不需要先从磁盘读出旧内容 */
	log_write(buf);
	buffer_put(buf);
	return block_num;
}

/* inode_cache初始化 */
void inode_init()
{
	spinlock_init(&lk_inode_cache, "inode_cache");
	for (int i = 0; i < N_INODE; i++) {
		inode_cache[i].valid_info = false;
		inode_cache[i].inode_num = INVALID_INODE_NUM;
		inode_cache[i].ref = 0;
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
	/* 0号block不可能是有效的data block(它是superblock), 因此0代表"这个格子是空的" */
	if (block_num == 0)
		return true;

	bool meet_empty = false;

	/* 索引块: 先递归释放它指向的所有block, 遇到空格子说明到文件末尾了 */
	if (level > 0) {
		buffer_t *buf = buffer_get(block_num);
		uint32 *entries = (uint32 *)buf->data;
		for (uint32 i = 0; i < INDEX_PER_BLOCK; i++) {
			meet_empty = __free_data_blocks(entries[i], level - 1);
			if (meet_empty)
				break;
		}
		buffer_put(buf);
	}

	/* 最后释放它自己 (数据块/索引块都一样) */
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

	/* 13个格子全部用满也是合法的(文件达到容量上限), 此时没有遇到空格子 */
}

/*
	在一个索引块里查找(必要时创建)逻辑块的物理序号
	slot: 存放这个索引块序号的位置 (inode->index[i] 或者上一级索引块里的某个格子)
	level: 这个索引块下面还有几层 (1: 格子里直接是data block序号; 2: 格子里是下一级索引块序号)
	off: 目标逻辑块在这个索引块覆盖范围内的偏移
	dirty: 如果修改了*slot的值, 设为true (调用者负责把slot所在的block写回)
	失败(磁盘已满/不允许分配)返回-1
*/
static uint32 locate_indirect(uint32 *slot, uint32 level, uint32 off, bool alloc, bool *dirty)
{
	/* 索引块本身还不存在: 先分配它 (注意分配顺序: 先父后子, 和页表的生长类似) */
	if (*slot == 0) {
		if (!alloc)
			return (uint32)-1;
		uint32 index_block = alloc_zeroed_block();
		if (index_block == (uint32)-1)
			return (uint32)-1;
		*slot = index_block;
		*dirty = true;
	}

	buffer_t *buf = buffer_get(*slot);
	uint32 *entries = (uint32 *)buf->data;
	bool child_dirty = false;
	uint32 result;

	if (level == 1) {
		uint32 *entry = &entries[off];
		if (*entry == 0 && alloc) {
			uint32 data_block = alloc_zeroed_block();
			if (data_block != (uint32)-1) {
				*entry = data_block;
				child_dirty = true;
			}
		}
		result = (*entry == 0) ? (uint32)-1 : *entry;
	} else {
		result = locate_indirect(&entries[off / INDEX_PER_BLOCK], level - 1,
			off % INDEX_PER_BLOCK, alloc, &child_dirty);
	}

	if (child_dirty)
		log_write(buf);
	buffer_put(buf);
	return result;
}

/*
	获取inode第logical_block_num个block的物理序号block_num
	alloc == false: 只查找, 目标block不存在返回-1
	alloc == true: 目标block不存在则申请 (调用者保证它只比已分配区域多1个block, 即文件不存在空洞)
	成功返回block_num, 失败返回-1
	注意: 可能会修改inode_index, 调用者负责把inode写回磁盘
*/
static uint32 locate_block(uint32 *inode_index, uint32 logical_block_num, bool alloc)
{
	bool dirty = false; /* 对inode_index的修改由调用者持久化, 这里不需要 */

	/* 直接映射 */
	if (logical_block_num < INODE_BLOCK_INDEX_1) {
		if (inode_index[logical_block_num] == 0) {
			if (!alloc)
				return (uint32)-1;
			uint32 block_num = alloc_zeroed_block();
			if (block_num == (uint32)-1)
				return (uint32)-1;
			inode_index[logical_block_num] = block_num;
		}
		return inode_index[logical_block_num];
	}

	/* 一级间接映射: 2个格子, 每个格子管理1个索引块(1024个data block) */
	if (logical_block_num < INODE_BLOCK_INDEX_2) {
		uint32 off = logical_block_num - INODE_BLOCK_INDEX_1;
		return locate_indirect(&inode_index[INODE_INDEX_1 + off / INDEX_PER_BLOCK], 1,
			off % INDEX_PER_BLOCK, alloc, &dirty);
	}

	/* 二级间接映射: 1个格子, 管理1个索引块的索引块 */
	if (logical_block_num < INODE_BLOCK_INDEX_3) {
		uint32 off = logical_block_num - INODE_BLOCK_INDEX_2;
		return locate_indirect(&inode_index[INODE_INDEX_2], 2, off, alloc, &dirty);
	}

	return (uint32)-1; /* 超出文件容量上限 */
}

static uint32 locate_or_add_block(uint32 *inode_index, uint32 logical_block_num)
{
	return locate_block(inode_index, logical_block_num, true);
}

/*
	Astra拓展: 返回inode的第logical_block_num个数据块 (目录按块访问自己的数据)
	含义同locate_block; alloc为真时index[]可能被修改, 调用者负责把inode写回磁盘
*/
uint32 inode_data_block(inode_t *ip, uint32 logical_block_num, bool alloc)
{
	assert(sleeplock_holding(&ip->slk), "inode_data_block: slk not held");
	return locate_block(ip->disk_info.index, logical_block_num, alloc);
}

/*---------------------关于inode的管理: get dup lock unlock put----------------------*/

/* 
	磁盘里的inode <-> 内存里的inode
	调用者需要持有ip->slk并设置合理的inode_num
*/
void inode_rw(inode_t *ip, bool write)
{
	assert(sleeplock_holding(&ip->slk), "inode_rw: slk not held");
	assert(ip->inode_num < sb.total_inodes, "inode_rw: invalid inode_num");

	uint32 block_num = sb.inode_firstblock + ip->inode_num / INODE_PER_BLOCK;
	buffer_t *buf = buffer_get(block_num);
	inode_disk_t *dp = (inode_disk_t *)buf->data + ip->inode_num % INODE_PER_BLOCK;

	if (write) {
		*dp = ip->disk_info;
		log_write(buf);
	} else {
		ip->disk_info = *dp;
		ip->valid_info = true;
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
	inode_t *free_slot = NULL;

	spinlock_acquire(&lk_inode_cache);
	for (int i = 0; i < N_INODE; i++) {
		inode_t *ip = &inode_cache[i];
		if (ip->ref > 0 && ip->inode_num == inode_num) {
			ip->ref++;
			spinlock_release(&lk_inode_cache);
			return ip;
		}
		if (ip->ref == 0 && free_slot == NULL)
			free_slot = ip;
	}

	assert(free_slot != NULL, "inode_get: inode_cache is full");
	/* 空闲inode只是一个壳: 内容要等inode_lock时再从磁盘读 */
	free_slot->inode_num = inode_num;
	free_slot->valid_info = false;
	free_slot->ref = 1;
	spinlock_release(&lk_inode_cache);
	return free_slot;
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

	/* 在内存里填好新inode, 再写入inode_region */
	memset(&ip->disk_info, 0, sizeof(ip->disk_info));
	ip->disk_info.type = type;
	ip->disk_info.major = major;
	ip->disk_info.minor = minor;
	ip->disk_info.nlink = 1;
	ip->disk_info.size = 0;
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
	if (!ip->valid_info)
		inode_rw(ip, false);
}

/*
	解锁inode
*/
void inode_unlock(inode_t *ip)
{
	assert(sleeplock_holding(&ip->slk), "inode_unlock: slk not held");
	sleeplock_release(&ip->slk);
}

/*
	与inode_get相对应, 调用者释放inode资源
	如果达成某些条件, 可能触发彻底删除
*/
void inode_put(inode_t* ip)
{
	spinlock_acquire(&lk_inode_cache);
	assert(ip->ref > 0, "inode_put: ref underflow");

	/*
		我是最后一个使用者, 并且磁盘上已经没有任何目录项指向它了(nlink == 0):
		这个inode和它的数据都不会再被需要, 应当彻底删除。
		ref == 1保证了没有其他进程持有或者正在等待ip->slk, 因此下面拿睡眠锁不会睡眠
	*/
	if (ip->ref == 1 && ip->valid_info && ip->disk_info.nlink == 0) {
		sleeplock_acquire(&ip->slk);
		spinlock_release(&lk_inode_cache); /* 删除过程要读写磁盘(会睡眠), 不能持有自旋锁 */
		inode_delete(ip);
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
	assert(sleeplock_holding(&ip->slk), "inode_delete: slk not held");
	assert(ip->valid_info, "inode_delete: invalid info");

	/* 先释放data region, 再释放inode */
	free_data_blocks(ip->disk_info.index);
	memset(&ip->disk_info, 0, sizeof(ip->disk_info));
	inode_rw(ip, true); /* inode_region里不留下旧内容 */
	bitmap_free_inode(ip->inode_num);
	ip->valid_info = false;
}

/*
	Astra拓展: 把inode的数据清空 (归还所有数据块和索引块), inode本身保留
	只修改位图块和这个inode所在的块, 一个事务装得下 (位图块在日志里单独预留)
	注意: 调用者需要持有ip->slk, 并处于文件系统操作之内
*/
void inode_truncate(inode_t *ip)
{
	assert(sleeplock_holding(&ip->slk), "inode_truncate: slk not held");
	free_data_blocks(ip->disk_info.index); /* 本来就是空文件时什么都不做 */
	memset(ip->disk_info.index, 0, sizeof(ip->disk_info.index));
	ip->disk_info.size = 0;
	inode_rw(ip, true);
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
	assert(sleeplock_holding(&ip->slk), "inode_read_data: slk not held");

	if (offset >= ip->disk_info.size)
		return 0;
	if (len > ip->disk_info.size - offset)
		len = ip->disk_info.size - offset;

	uint32 total = 0;
	while (total < len) {
		uint32 cur = offset + total;
		uint32 block_off = cur % BLOCK_SIZE;
		uint32 cut_len = MIN(len - total, BLOCK_SIZE - block_off);

		uint32 block_num = locate_block(ip->disk_info.index, cur / BLOCK_SIZE, false);
		if (block_num == (uint32)-1)
			break; /* 读到了文件里的空洞(只可能出现在目录里) */

		buffer_t *buf = buffer_get(block_num);
		if (is_user_dst) {
			if (uvm_copyout(myproc()->mm->pgtbl, (uint64)dst + total, (uint64)(buf->data + block_off), cut_len) < 0) {
				buffer_put(buf); /* 用户给了非法地址: 返回已经成功读到的部分 */
				break;
			}
		} else
			memmove((uint8 *)dst + total, buf->data + block_off, cut_len);
		buffer_put(buf);

		total += cut_len;
	}
	return total;
}

/*
	基于inode的数据写入
	inode管理的数据空间逻辑上是一个连续的数组data
	需要拷贝src(用户态地址/内核态地址)到data[offset,offset+len)
	返回写入的数据量(字节)
*/
uint32 inode_write_data(inode_t *ip, uint32 offset, uint32 len, void *src, bool is_user_src)
{
	assert(sleeplock_holding(&ip->slk), "inode_write_data: slk not held");

	/* 数据流不允许有空洞, 并且文件不能超过容量上限 */
	if (offset > ip->disk_info.size)
		return 0;
	if (len > INODE_MAX_SIZE - offset)
		len = INODE_MAX_SIZE - offset;

	uint32 total = 0;
	while (total < len) {
		uint32 cur = offset + total;
		uint32 block_off = cur % BLOCK_SIZE;
		uint32 cut_len = MIN(len - total, BLOCK_SIZE - block_off);

		/* 先确认用户地址可读, 再分配数据块; 一段不超过一页, 只需检查首尾两个字节 */
		uint8 probe;
		if (is_user_src &&
			(uvm_copyin(myproc()->mm->pgtbl, (uint64)&probe, (uint64)src + total, 1) < 0 ||
			 uvm_copyin(myproc()->mm->pgtbl, (uint64)&probe, (uint64)src + total + cut_len - 1, 1) < 0))
			break;

		uint32 block_num = locate_or_add_block(ip->disk_info.index, cur / BLOCK_SIZE);
		if (block_num == (uint32)-1)
			break; /* 磁盘已满或者文件达到了上限 */

		buffer_t *buf = buffer_get(block_num);
		if (is_user_src) {
			if (uvm_copyin(myproc()->mm->pgtbl, (uint64)(buf->data + block_off), (uint64)src + total, cut_len) < 0) {
				buffer_put(buf); /* 用户给了非法地址: 已写入的部分仍然有效 */
				break;
			}
		} else
			memmove(buf->data + block_off, (uint8 *)src + total, cut_len);
		log_write(buf);
		buffer_put(buf);

		total += cut_len;
	}

	/* index和size可能发生了变化, 把inode写回磁盘 */
	if (total > 0) {
		if (offset + total > ip->disk_info.size)
			ip->disk_info.size = offset + total;
		inode_rw(ip, true);
	}
	return total;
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
