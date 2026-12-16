/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab7 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"
#include "../net/mod.h"

super_block_t sb; /* 超级块 */

file_t file_table[N_FILE]; // 文件资源池
spinlock_t lk_file_table;  // 保护它的锁 (file->ref)

/* 初始化file_table */
void file_init()
{
	spinlock_init(&lk_file_table, "file_table");
	for (int i = 0; i < N_FILE; i++) {
		file_table[i].ip = NULL;
		file_table[i].ref = 0;
	}
}

/* 从file_table中获取1个空闲file (ref=1), 资源耗尽返回NULL */
file_t* file_alloc()
{
	spinlock_acquire(&lk_file_table);
	for (int i = 0; i < N_FILE; i++) {
		file_t *file = &file_table[i];
		if (file->ref == 0) {
			file->ref = 1;
			file->type = FILE_TYPE_INODE;
			file->pipe = NULL;
			file->ip = NULL;
			file->readable = false;
			file->writbale = false;
			file->append = false;
			file->offset = 0;
			spinlock_release(&lk_file_table);
			return file;
		}
	}
	spinlock_release(&lk_file_table);
	return NULL;
}

/* 放弃刚刚由file_alloc得到、还没有使用的file */
void file_free_unused(file_t *file)
{
	spinlock_acquire(&lk_file_table);
	file->ref = 0;
	spinlock_release(&lk_file_table);
}

/*
	根据路径打开文件 (指定打开模式)
	FILE_OPEN_CREATE: 文件不存在时创建普通文件
	FILE_OPEN_READ / FILE_OPEN_WRITE: 要求文件可读/可写, 至少指定一个
	FILE_OPEN_APPEND: 记在file里, 写入时生效 (FILE_OPEN_TRUNC不在这里处理, 见sys_open)
	成功返回file, 失败返回NULL
*/
file_t* file_open(char *path, uint32 open_mode)
{
	if ((open_mode & (FILE_OPEN_READ | FILE_OPEN_WRITE)) == 0)
		return NULL;

	/* step-1: 找到(或创建)inode */
	inode_t *ip = path_to_inode(path);
	if (ip == NULL && (open_mode & FILE_OPEN_CREATE))
		ip = path_create_inode(path, INODE_TYPE_DATA, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
	if (ip == NULL)
		return NULL;

	/* step-2: 检查打开模式是否合法 */
	inode_lock(ip);
	bool legal = true;
	if (ip->disk_info.type == INODE_TYPE_DIR)
		legal = !(open_mode & FILE_OPEN_WRITE);  /* 目录不能当作数据写入 */
	else if (ip->disk_info.type == INODE_TYPE_DIVICE)
		legal = device_open_check(ip->disk_info.major, open_mode);
	inode_unlock(ip);

	/* step-3: 占用一个file */
	file_t *file = legal ? file_alloc() : NULL;
	if (file == NULL) {
		inode_put(ip);
		return NULL;
	}
	file->ip = ip;
	file->readable = (open_mode & FILE_OPEN_READ) != 0;
	file->writbale = (open_mode & FILE_OPEN_WRITE) != 0;
	file->append = (open_mode & FILE_OPEN_APPEND) != 0;
	file->offset = 0;
	return file;
}

/*
	Astra拓展: 清空一个可写打开的数据文件 (O_TRUNC), 其他类型的文件不受影响
	要在文件系统操作(begin_op)之内调用
*/
void file_truncate(file_t *file)
{
	if (!file->writbale)
		return;
	inode_t *ip = file->ip;
	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DATA)
		inode_truncate(ip);
	inode_unlock(ip);
}

/* 关闭文件: 引用数减到0时释放file, 并放弃对inode的引用 */
void file_close(file_t *file)
{
	spinlock_acquire(&lk_file_table);
	assert(file->ref > 0, "file_close: ref underflow");
	if (--file->ref > 0) {
		spinlock_release(&lk_file_table);
		return;
	}
	uint8 type = file->type;
	pipe_t *pp = file->pipe;
	int sock = file->sock;
	int pty = file->pty;
	uint32 pty_gen = file->pty_gen;
	bool is_write_end = file->writbale;
	inode_t *ip = file->ip;
	file->ip = NULL;
	file->pipe = NULL;
	spinlock_release(&lk_file_table);

	if (type == FILE_TYPE_PIPE)
		pipe_close(pp, is_write_end);
	else if (type == FILE_TYPE_SOCK)
		net_close(sock);
	else if (type == FILE_TYPE_PTY_MASTER || type == FILE_TYPE_PTY_SLAVE)
		pty_close(pty, pty_gen, type == FILE_TYPE_PTY_MASTER);
	else
		inode_put(ip); /* 可能触发inode的删除(读写磁盘), 不能持自旋锁 */
}

/*
	放开一个引用, 但不做最后一次释放: 引用数大于1时减1并返回true; 否则什么也不做, 返回false
	调用者在返回false时应当在文件系统操作(begin_op)之内调用file_close, 因为最后一次释放可能要写磁盘
*/
bool file_put_if_shared(file_t *file)
{
	spinlock_acquire(&lk_file_table);
	bool shared = file->ref > 1;
	if (shared)
		file->ref--;
	spinlock_release(&lk_file_table);
	return shared;
}

/* 读取文件内容, 返回读到的字节数量 */
uint32 file_read(file_t* file, uint32 len, uint64 dst, bool is_user_dst)
{
	if (!file->readable)
		return 0;
	if (file->type == FILE_TYPE_PIPE)
		return pipe_read(file->pipe, len, dst, is_user_dst);
	if (file->type == FILE_TYPE_SOCK)
		return is_user_dst ? net_read(file->sock, len, dst) : 0;
	if (file->type == FILE_TYPE_PTY_MASTER)
		return is_user_dst ? pty_master_read(file->pty, len, dst) : 0;
	if (file->type == FILE_TYPE_PTY_SLAVE)
		return tty_read(file->pty, file->pty_gen, len, dst, is_user_dst);

	inode_t *ip = file->ip;
	uint32 read_len = 0;

	inode_lock(ip);
	uint16 type = ip->disk_info.type;
	if (type == INODE_TYPE_DATA) {
		read_len = inode_read_data(ip, file->offset, len, (void*)dst, is_user_dst);
		file->offset += read_len;
		inode_unlock(ip);
	} else if (type == INODE_TYPE_DIVICE) {
		uint16 major = ip->disk_info.major;
		inode_unlock(ip); /* 设备可能长时间阻塞(例如等待键盘输入), 不能一直占着inode锁 */
		read_len = device_read_data(major, len, dst, is_user_dst);
	} else {
		inode_unlock(ip); /* 目录的内容通过get_dentries获取, 不支持直接read */
	}
	return read_len;
}

/* 写入文件内容, 返回写入的字节数量 */
uint32 file_write(file_t* file, uint32 len, uint64 src, bool is_user_src)
{
	if (!file->writbale)
		return 0;
	if (file->type == FILE_TYPE_PIPE)
		return pipe_write(file->pipe, len, src, is_user_src);
	if (file->type == FILE_TYPE_SOCK)
		return is_user_src ? net_write(file->sock, len, src) : 0;
	if (file->type == FILE_TYPE_PTY_MASTER)
		return is_user_src ? pty_master_write(file->pty, len, src) : 0;
	if (file->type == FILE_TYPE_PTY_SLAVE)
		return tty_write(file->pty, file->pty_gen, len, src, is_user_src);

	inode_t *ip = file->ip;
	uint32 write_len = 0;

	inode_lock(ip);
	uint16 type = ip->disk_info.type;
	if (type == INODE_TYPE_DATA) {
		inode_unlock(ip);
		/*
			一个事务能容纳的修改有限(见log.c), 所以把大的写入拆成每次最多WRITE_CHUNK字节,
			每一段是一个独立的文件系统操作: 断电时最多丢掉最后几段, 已经写完的段不受影响。
			begin_op必须在锁inode之前调用 (否则可能与等待提交的进程互相等待)
		*/
		while (write_len < len) {
			uint32 chunk = MIN(len - write_len, (uint32)WRITE_CHUNK);
			begin_op();
			inode_lock(ip);
			/*
				Astra拓展: 写入位置在inode锁内决定
				追加方式: 总是写在当时的末尾, 所以多个进程追加同一个文件时, 每一段不会互相覆盖
				其他方式: 文件可能已经被别的打开者清空, offset超过了末尾; 文件里不能有空洞, 改为接在末尾写
			*/
			if (file->append || file->offset > ip->disk_info.size)
				file->offset = ip->disk_info.size;
			uint32 n = inode_write_data(ip, file->offset, chunk, (void*)(src + write_len), is_user_src);
			file->offset += n;
			inode_unlock(ip);
			end_op();
			write_len += n;
			if (n < chunk)
				break; /* 磁盘满、文件达到上限或者用户地址非法 */
		}
	} else if (type == INODE_TYPE_DIVICE) {
		uint16 major = ip->disk_info.major;
		inode_unlock(ip);
		write_len = device_write_data(major, len, src, is_user_src);
	} else {
		inode_unlock(ip);
	}
	return write_len;
}

/*
	读/写指针的移动
	对于不合理的lseek_offset, 只做尽力而为的移动: 结果被限制在[0, size]内
	(inode_write_data不允许数据之间存在空洞, 所以offset不能超过size)
	返回新的file->offset
*/
uint32 file_lseek(file_t *file, uint32 lseek_offset, uint32 lseek_flag)
{
	if (file->type != FILE_TYPE_INODE)
		return 0; /* 管道和套接字不能定位 */
	inode_t *ip = file->ip;

	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DIVICE) {
		inode_unlock(ip);
		return file->offset; /* 设备文件没有"位置"的概念 */
	}

	uint64 size = ip->disk_info.size;
	uint64 new_offset = file->offset;
	switch (lseek_flag) {
	case FILE_LSEEK_SET:
		new_offset = lseek_offset;
		break;
	case FILE_LSEEK_ADD:
		new_offset = (uint64)file->offset + lseek_offset;
		break;
	case FILE_LSEEK_SUB:
		new_offset = file->offset > lseek_offset ? file->offset - lseek_offset : 0;
		break;
	default:
		break;
	}
	if (new_offset > size)
		new_offset = size;
	file->offset = (uint32)new_offset;
	inode_unlock(ip);

	return file->offset;
}

/* file->ref++ with lock protect */
file_t* file_dup(file_t* file)
{
	spinlock_acquire(&lk_file_table);
	assert(file->ref > 0, "file_dup: ref is zero");
	file->ref++;
	spinlock_release(&lk_file_table);
	return file;
}

/* 获取文件参数并拷贝到用户空间, 成功返回0, 失败返回-1 */
uint32 file_get_stat(file_t* file, uint64 user_dst)
{
	file_stat_t stat;
	if (file->type == FILE_TYPE_PTY_MASTER || file->type == FILE_TYPE_PTY_SLAVE) {
		memset(&stat, 0, sizeof(stat));
		stat.type = INODE_TYPE_DIVICE; // isatty按文件类型判断
	} else if (file->type != FILE_TYPE_INODE) {
		return (uint32)-1;
	} else {
		inode_t *ip = file->ip;
		inode_lock(ip);
		stat.type = ip->disk_info.type;
		stat.nlink = ip->disk_info.nlink;
		stat.size = ip->disk_info.size;
		stat.inode_num = ip->inode_num;
		stat.offset = file->offset;
		inode_unlock(ip);
	}

	if (uvm_copyout(myproc()->mm->pgtbl, user_dst, (uint64)&stat, sizeof(stat)) < 0)
		return (uint32)-1;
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

/* 文件系统初始化 */
void fs_init()
{
	/* 1. 初始化block缓冲系统 */
	buffer_init();

	/* 2. 读入超级块并检查魔数 */
	buffer_t *buf = buffer_get(FS_SB_BLOCK);
	memmove(&sb, buf->data, sizeof(sb));
	buffer_put(buf);
	assert(sb.magic_num == FS_MAGIC, "fs_init: bad magic number");
	assert(sb.block_size == BLOCK_SIZE, "fs_init: bad block size");

	/* 3. 输出磁盘布局信息 (for debug) */
	sb_print();

	/* 4. 初始化inode缓存和file_table */
	inode_init();
	dentry_init();
	file_init();

#ifdef FS_SELFTEST
	fs_selftest(); /* Lab8的自测依赖干净的磁盘布局, 所以这种情况下不创建设备文件 */
#elif !defined(LAB_SELFTEST)
	/* 5. 日志: 重放上次断电前已经提交的事务 (要在读位图、创建设备文件之前) */
	log_init();
	/* 6. 保证/dev下的设备文件存在 */
	begin_op();
	device_init();
	end_op();
	/* 7. 统计空闲数据块和inode (df使用; lab7/lab8的测试不扫描, 以免改变缓冲区的使用情况) */
	bitmap_count_init();
#endif
}
