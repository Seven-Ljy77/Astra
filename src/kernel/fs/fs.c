#include "mod.h"

super_block_t sb; /* 超级块 */

file_t file_table[N_FILE]; // 文件资源池
spinlock_t lk_file_table; // 保护它的锁

/* 初始化file_table */
void file_init()
{
	spinlock_init(&lk_file_table, "file_table");
	memset(file_table, 0, sizeof(file_table));
}

/* 从file_table中获取1个空闲file */
file_t* file_alloc()
{
	spinlock_acquire(&lk_file_table);
	for (int i = 0; i < N_FILE; i++) {
		if (file_table[i].ref == 0) {
			file_table[i].ref = 1;
			spinlock_release(&lk_file_table);
			return &file_table[i];
		}
	}
	spinlock_release(&lk_file_table);
	return NULL;
}

/*
	根据路径打开文件 (指定打开模式)
	成功返回file, 失败返回NULL
*/
file_t* file_open(char *path, uint32 open_mode)
{
	inode_t *ip = path_to_inode(path);

	if (ip == NULL && (open_mode & FILE_OPEN_CREATE)) {
		ip = path_create_inode(path, INODE_TYPE_DATA, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
		if (ip == NULL) /* 可能是别的进程抢先创建了同名文件 */
			ip = path_to_inode(path);
	}
	if (ip == NULL)
		return NULL;

	/* 打开模式与文件类型是否匹配 */
	bool allowed = true;
	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DIR)
		allowed = !(open_mode & FILE_OPEN_WRITE);
	else if (ip->disk_info.type == INODE_TYPE_DIVICE)
		allowed = device_open_check(ip->disk_info.major, open_mode);
	inode_unlock(ip);

	file_t *file = allowed ? file_alloc() : NULL;
	if (file == NULL) {
		inode_put(ip);
		return NULL;
	}

	file->ip = ip; /* 引用随file一起持有, 到file_close时归还 */
	file->readable = (open_mode & FILE_OPEN_READ) != 0;
	file->writbale = (open_mode & FILE_OPEN_WRITE) != 0;
	file->offset = 0;
	return file;
}

/* 关闭文件 */
void file_close(file_t *file)
{
	spinlock_acquire(&lk_file_table);
	assert(file->ref > 0, "file_close: ref");
	if (--file->ref > 0) {
		spinlock_release(&lk_file_table);
		return;
	}
	/* 解锁后这个slot可能立刻被别人占用, 先把ip取出来 */
	inode_t *ip = file->ip;
	file->ip = NULL;
	spinlock_release(&lk_file_table);

	inode_put(ip); /* 可能触发磁盘操作, 不能持有自旋锁 */
}

/* 读取文件内容, 返回读到的字节数量 */
uint32 file_read(file_t* file, uint32 len, uint64 dst, bool is_user_dst)
{
	if (!file->readable)
		return 0;

	inode_t *ip = file->ip;
	uint32 read_len = 0;

	inode_lock(ip);
	switch (ip->disk_info.type) {
		case INODE_TYPE_DATA:
			/* offset由父子进程共享, 在inode锁内更新 */
			read_len = inode_read_data(ip, file->offset, len, (void *)dst, is_user_dst);
			file->offset += read_len;
			break;
		case INODE_TYPE_DIR:
			read_len = dentry_transmit(ip, dst, len, is_user_dst);
			break;
		case INODE_TYPE_DIVICE: {
			uint16 major = ip->disk_info.major;
			inode_unlock(ip); /* 读stdin可能长时间睡眠, 不能带着inode锁 */
			return device_read_data(major, len, dst, is_user_dst);
		}
		default:
			break;
	}
	inode_unlock(ip);

	return read_len;
}

/* 写入文件内容, 返回写入的字节数量 */
uint32 file_write(file_t* file, uint32 len, uint64 src, bool is_user_src)
{
	if (!file->writbale)
		return 0;

	inode_t *ip = file->ip;
	uint32 write_len = 0;

	inode_lock(ip);
	switch (ip->disk_info.type) {
		case INODE_TYPE_DATA:
			write_len = inode_write_data(ip, file->offset, len, (void *)src, is_user_src);
			file->offset += write_len;
			break;
		case INODE_TYPE_DIVICE: {
			uint16 major = ip->disk_info.major;
			inode_unlock(ip);
			return device_write_data(major, len, src, is_user_src);
		}
		default: /* 目录只能通过dentry操作修改 */
			break;
	}
	inode_unlock(ip);

	return write_len;
}

/* 
	读/写指针的移动
	对于不合理的lseek_offset, 只做尽力而为的移动
	返回新的file->offset
*/
uint32 file_lseek(file_t *file, uint32 lseek_offset, uint32 lseek_flag)
{
	inode_t *ip = file->ip;

	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DATA) {
		uint32 size = ip->disk_info.size;
		uint32 offset = file->offset;

		if (lseek_flag == FILE_LSEEK_SET)
			offset = lseek_offset;
		else if (lseek_flag == FILE_LSEEK_ADD)
			offset = (lseek_offset > size - MIN(offset, size)) ? size : offset + lseek_offset;
		else if (lseek_flag == FILE_LSEEK_SUB)
			offset = (lseek_offset > offset) ? 0 : offset - lseek_offset;

		/* 文件不允许有空洞, 指针最多停在末尾 */
		file->offset = MIN(offset, size);
	}
	uint32 result = file->offset;
	inode_unlock(ip);

	return result;
}

/* file->ref++ with lock protect */
file_t* file_dup(file_t* file)
{
	spinlock_acquire(&lk_file_table);
	assert(file->ref > 0, "file_dup: ref");
	file->ref++;
	spinlock_release(&lk_file_table);
	return file;
}

/* 获取文件参数, 成功返回0, 失败返回-1 */
uint32 file_get_stat(file_t* file, uint64 user_dst)
{
	file_stat_t stat;
	inode_t *ip = file->ip;

	inode_lock(ip);
	stat.type = ip->disk_info.type;
	stat.nlink = ip->disk_info.nlink;
	stat.size = ip->disk_info.size;
	stat.inode_num = ip->inode_num;
	stat.offset = file->offset;
	inode_unlock(ip);

	uvm_copyout(myproc()->pgtbl, user_dst, (uint64)&stat, sizeof(stat));
	return 0;
}

/* 基于superblock输出磁盘布局信息 (for debug) */
static void sb_print()
{
	printf("\ndisk layout information:\n");
	printf("1. super block:  block[0]\n");
	printf("2. inode bitmap: block[%d - %d]\n", sb.inode_bitmap_firstblock,
		sb.inode_bitmap_firstblock + sb.inode_bitmap_blocks - 1);
	printf("3. inode region: block[%d - %d]\n", sb.inode_firstblock,
		sb.inode_firstblock + sb.inode_blocks - 1);
	printf("4. data bitmap:  block[%d - %d]\n", sb.data_bitmap_firstblock,
		sb.data_bitmap_firstblock + sb.data_bitmap_blocks - 1);
	printf("5. data region:  block[%d - %d]\n", sb.data_firstblock,
		sb.data_firstblock + sb.data_blocks - 1);
	printf("block size = %d Byte, total size = %d MB, total inode = %d\n\n", sb.block_size,
		(int)((unsigned long long)(sb.total_blocks) * sb.block_size / 1024 / 1024), sb.total_inodes);
}

/* 文件系统初始化 (需要进程上下文: 读磁盘会睡眠) */
void fs_init()
{
	buffer_init();

	buffer_t *buf = buffer_get(FS_SB_BLOCK);
	memmove(&sb, buf->data, sizeof(sb));
	buffer_put(buf);

	assert(sb.magic_num == FS_MAGIC, "fs_init: bad magic number");
	assert(sb.block_size == BLOCK_SIZE, "fs_init: bad block size");

	sb_print();

	inode_init();
	file_init();
	device_init(); /* 依赖inode层: 可能需要在磁盘上创建/dev下的设备文件 */
}
