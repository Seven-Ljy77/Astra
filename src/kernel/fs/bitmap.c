/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab7 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

extern super_block_t sb;

/*
	空闲数据块/空闲inode计数 (df命令使用)
	挂载时扫描一遍位图得到初值(bitmap_count_init), 之后在每次分配/释放时增减, 查询时不必再扫描位图
	counted为false时(lab7/lab8的测试模式没有扫描)计数无效
*/
static uint32 free_blocks, free_inodes;
static bool counted;

/* 统计位图中前valid个bit里有多少个0 */
static uint32 count_zero_bits(uint32 bitmap_block_num, uint32 valid)
{
	buffer_t *buf = buffer_get(bitmap_block_num);
	uint32 zeros = 0;
	for (uint32 i = 0; i < valid; i++) {
		if (i % BIT_PER_BYTE == 0 && i + BIT_PER_BYTE <= valid && buf->data[i / BIT_PER_BYTE] == 0) {
			zeros += BIT_PER_BYTE; /* 整字节为0: 一次数8个 */
			i += BIT_PER_BYTE - 1;
			continue;
		}
		if ((buf->data[i / BIT_PER_BYTE] & (1U << (i % BIT_PER_BYTE))) == 0)
			zeros++;
	}
	buffer_put(buf);
	return zeros;
}

/* 挂载时扫描两个位图, 得到空闲数据块和空闲inode的数量 */
void bitmap_count_init()
{
	uint32 fb = 0, fi = 0;
	for (uint32 i = 0; i < sb.data_bitmap_blocks; i++) {
		uint32 valid = (i + 1) * BIT_PER_BLOCK > sb.data_blocks ? sb.data_blocks - i * BIT_PER_BLOCK : BIT_PER_BLOCK;
		fb += count_zero_bits(sb.data_bitmap_firstblock + i, valid);
	}
	for (uint32 i = 0; i < sb.inode_bitmap_blocks; i++) {
		uint32 valid = (i + 1) * BIT_PER_BLOCK > sb.total_inodes ? sb.total_inodes - i * BIT_PER_BLOCK : BIT_PER_BLOCK;
		fi += count_zero_bits(sb.inode_bitmap_firstblock + i, valid);
	}
	free_blocks = fb;
	free_inodes = fi;
	__sync_synchronize();
	counted = true;
}

/* 查询空闲数据块/空闲inode数量, 计数无效时返回false */
bool bitmap_free_count(uint32 *blocks, uint32 *inodes)
{
	*blocks = __sync_fetch_and_add(&free_blocks, 0);
	*inodes = __sync_fetch_and_add(&free_inodes, 0);
	return counted;
}

/*
	查询一个block中的所有bit, 找到空闲bit, 设置1并返回
	如果没有空闲bit, 返回-1
*/ 
static uint32 bitmap_search_and_set(uint32 bitmap_block_num, uint32 valid_count)
{
	buffer_t *buf = buffer_get(bitmap_block_num); /* 持有睡眠锁期间, 别的进程无法同时修改这个bitmap block */

	/* 逐字节扫描, 整字节全为1时直接跳过; 只看前valid_count个bit */
	for (uint32 byte = 0; byte * BIT_PER_BYTE < valid_count; byte++) {
		if (buf->data[byte] == 0xFF)
			continue;
		for (uint32 shift = 0; shift < BIT_PER_BYTE; shift++) {
			uint32 index = byte * BIT_PER_BYTE + shift;
			if (index >= valid_count)
				break;
			uint8 mask = (uint8)(1U << shift);
			if ((buf->data[byte] & mask) == 0) {
				buf->data[byte] |= mask;
				log_write(buf); /* 登记到当前事务, 提交时写盘 */
				buffer_put(buf);
				return index;
			}
		}
	}

	buffer_put(buf);
	return (uint32)-1;
}

/* 
	将block中第index个bit设为0
*/
static void bitmap_clear(uint32 bitmap_block_num, uint32 index)
{
	buffer_t *buf = buffer_get(bitmap_block_num);
	uint8 mask = (uint8)(1U << (index % BIT_PER_BYTE));

	/* 释放一个本来就没有分配的资源, 说明上层逻辑有bug */
	assert((buf->data[index / BIT_PER_BYTE] & mask) != 0, "bitmap_clear: bit not allocated");
	buf->data[index / BIT_PER_BYTE] &= (uint8)~mask;
	log_write(buf);
	buffer_put(buf);
}

/*
	获取一个空闲block, 将data_bitmap对应bit设为1
	返回这个block的全局序号
*/
uint32 bitmap_alloc_block()
{
	for (uint32 i = 0; i < sb.data_bitmap_blocks; i++) {
		/* 最后一个bitmap block可能只有一部分bit有效 */
		uint32 valid = BIT_PER_BLOCK;
		if ((i + 1) * BIT_PER_BLOCK > sb.data_blocks)
			valid = sb.data_blocks - i * BIT_PER_BLOCK;
		uint32 index = bitmap_search_and_set(sb.data_bitmap_firstblock + i, valid);
		if (index != (uint32)-1) {
			__sync_fetch_and_sub(&free_blocks, 1);
			return sb.data_firstblock + i * BIT_PER_BLOCK + index;
		}
	}
	return (uint32)-1; /* 数据区已满 */
}

/*
	获取一个空闲inode, 将inode_bitmap对应bit设为1
	返回这个inode的全局序号
*/
uint32 bitmap_alloc_inode()
{
	for (uint32 i = 0; i < sb.inode_bitmap_blocks; i++) {
		uint32 valid = BIT_PER_BLOCK;
		if ((i + 1) * BIT_PER_BLOCK > sb.total_inodes)
			valid = sb.total_inodes - i * BIT_PER_BLOCK;
		uint32 index = bitmap_search_and_set(sb.inode_bitmap_firstblock + i, valid);
		if (index != (uint32)-1) {
			__sync_fetch_and_sub(&free_inodes, 1);
			return i * BIT_PER_BLOCK + index;
		}
	}
	return (uint32)-1; /* inode已用完 */
}

/* 释放一个block, 将data_bitmap对应bit设为0 */
void bitmap_free_block(uint32 block_num)
{
	assert(block_num >= sb.data_firstblock && block_num < sb.data_firstblock + sb.data_blocks,
		"bitmap_free_block: block out of data region");
	uint32 bit = block_num - sb.data_firstblock;
	bitmap_clear(sb.data_bitmap_firstblock + bit / BIT_PER_BLOCK, bit % BIT_PER_BLOCK);
	__sync_fetch_and_add(&free_blocks, 1);
}

/* 释放一个inode, 将inode_bitmap对应bit设为0 */
void bitmap_free_inode(uint32 inode_num)
{
	assert(inode_num < sb.total_inodes, "bitmap_free_inode: inode out of range");
	bitmap_clear(sb.inode_bitmap_firstblock + inode_num / BIT_PER_BLOCK, inode_num % BIT_PER_BLOCK);
	__sync_fetch_and_add(&free_inodes, 1);
}

/* 打印某个bitmap中所有分配出去的bit */
void bitmap_print(bool print_data_bitmap)
{
    uint32 first_block, bitmap_blocks, total_bits;
    uint32 global_base, current_bit = 0;

    if (print_data_bitmap) {
		printf("data bitmap alloced bits:\n");
        first_block = sb.data_bitmap_firstblock;
        bitmap_blocks = sb.data_bitmap_blocks;
        total_bits = sb.data_blocks;
        global_base = sb.data_firstblock;
    } else {
		printf("inode bitmap alloced bits:\n");
		first_block = sb.inode_bitmap_firstblock;
        bitmap_blocks = sb.inode_bitmap_blocks;
        total_bits = sb.total_inodes;
        global_base = 0;
    }

    for (uint32 block = 0; block < bitmap_blocks; block++)
	{
        uint32 bitmap_block_num = first_block + block;
        uint32 bits_in_this_block = BIT_PER_BLOCK;

        // 最后一个 block 可能不满
        if (current_bit + BIT_PER_BLOCK > total_bits)
            bits_in_this_block = total_bits - current_bit;

        buffer_t *buf = buffer_get(bitmap_block_num);

        // 遍历该 block 中的有效 bit
        for (uint32 byte = 0; byte < bits_in_this_block / BIT_PER_BYTE; byte++)
		{
            for (uint32 shift = 0; shift < BIT_PER_BYTE; shift++)
			{
                if (current_bit >= total_bits)
					break;

                uint8 mask = (uint8)(1U << shift);
                if (buf->data[byte] & mask)
                    printf("%d ", global_base + current_bit);
                current_bit++;
            }
        }
        buffer_put(buf);
    }
	printf("over!\n\n");
}
