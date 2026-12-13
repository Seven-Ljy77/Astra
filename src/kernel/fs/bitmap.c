#include "mod.h"

extern super_block_t sb;

/*
	查询一个block中的所有bit, 找到空闲bit, 设置1并返回
	如果没有空闲bit, 返回-1
*/ 
static uint32 bitmap_search_and_set(uint32 bitmap_block_num, uint32 valid_count)
{
	/* buffer的睡眠锁保证了"查找+置位"的原子性 */
	buffer_t *buf = buffer_get(bitmap_block_num);

	for (uint32 i = 0; i < valid_count; i++) {
		/* 整个字节都已分配时直接跳过, 写大文件时扫描量很大 */
		if (i % BIT_PER_BYTE == 0 && buf->data[i / BIT_PER_BYTE] == 0xFF) {
			i += BIT_PER_BYTE - 1;
			continue;
		}
		uint8 mask = (uint8)(1U << (i % BIT_PER_BYTE));
		if (buf->data[i / BIT_PER_BYTE] & mask)
			continue;
		buf->data[i / BIT_PER_BYTE] |= mask;
		buffer_write(buf);
		buffer_put(buf);
		return i;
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
	buf->data[index / BIT_PER_BYTE] &= (uint8)~(1U << (index % BIT_PER_BYTE));
	buffer_write(buf);
	buffer_put(buf);
}

/*
	遍历一个bitmap区域, 申请一个空闲bit
	返回它在整个区域内的序号, 没有空闲bit返回-1
*/
static uint32 bitmap_alloc(uint32 first_block, uint32 bitmap_blocks, uint32 total_bits)
{
	for (uint32 block = 0; block < bitmap_blocks; block++) {
		uint32 base = block * BIT_PER_BLOCK;
		/* 最后一个block可能只用了一部分 */
		uint32 valid = MIN(total_bits - base, BIT_PER_BLOCK);
		uint32 index = bitmap_search_and_set(first_block + block, valid);
		if (index != (uint32)-1)
			return base + index;
	}
	return (uint32)-1;
}

/*
	获取一个空闲block, 将data_bitmap对应bit设为1
	返回这个block的全局序号
*/
uint32 bitmap_alloc_block()
{
	uint32 index = bitmap_alloc(sb.data_bitmap_firstblock,
		sb.data_bitmap_blocks, sb.data_blocks);
	if (index == (uint32)-1)
		return (uint32)-1;
	return sb.data_firstblock + index;
}

/*
	获取一个空闲inode, 将inode_bitmap对应bit设为1
	返回这个inode的全局序号
*/
uint32 bitmap_alloc_inode()
{
	return bitmap_alloc(sb.inode_bitmap_firstblock,
		sb.inode_bitmap_blocks, sb.total_inodes);
}

/* 释放一个block, 将data_bitmap对应bit设为0 */
void bitmap_free_block(uint32 block_num)
{
	assert(block_num >= sb.data_firstblock &&
		block_num - sb.data_firstblock < sb.data_blocks, "bitmap_free_block: out of range");

	uint32 index = block_num - sb.data_firstblock;
	bitmap_clear(sb.data_bitmap_firstblock + index / BIT_PER_BLOCK, index % BIT_PER_BLOCK);
}

/* 释放一个inode, 将inode_bitmap对应bit设为0 */
void bitmap_free_inode(uint32 inode_num)
{
	assert(inode_num < sb.total_inodes, "bitmap_free_inode: out of range");

	bitmap_clear(sb.inode_bitmap_firstblock + inode_num / BIT_PER_BLOCK, inode_num % BIT_PER_BLOCK);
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
