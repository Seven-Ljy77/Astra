/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab8 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

/*
	出于简化目的的假设:
	如果inode_disk.type == INODE_TYPE_DIR
	那么inode_disk.size <= BLOCKSIZE (只有inode_disk.index[0]有效)
	也就是说, 单个目录最多包含BLOCKSIZE / sizeof(dentry)个目录项

	另外, INODE_TYPE_DATA要求数据之间没有空隙
	但是对于INODE_TYPE_DIR来说是无法做到的(目录项的删除很常见)
	因此, ip->size代表block中已经使用的空间大小
*/


/*----------------dentry的查找、增加、删除操作-----------------*/

/*
	在目录ip中查找是否存在名字为name的目录项
	如果找到了返回目录项中存储的inode_num
	如果没找到返回INVALID_INODE_NUM
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_search(inode_t *ip, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_search: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_search: not dir!");

	/* 目录还没有分配过block, 自然没有任何目录项 */
	if (ip->disk_info.index[0] == 0)
		return INVALID_INODE_NUM;

	uint32 inode_num = INVALID_INODE_NUM;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
		/* name[0] == 0 代表空闲槽位; 目录允许有空洞, 所以必须扫描整个block而不是只扫描[0, size) */
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			inode_num = de->inode_num;
			break;
		}
	}
	buffer_put(buf);
	return inode_num;
}

/*
	在目录ip中查找是否存在序号为inode_num的目录项
	如果存在则将它的名字拷贝到name(缓冲区至少MAXLEN_FILENAME字节), 返回name_len
	如果不存在则返回-1
	"."和".."不参与匹配: 它们指向自己/父目录, 不代表"某个名字下的子节点"
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_search_2(inode_t *ip, uint32 inode_num, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_search_2: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_search_2: not dir!");

	if (ip->disk_info.index[0] == 0)
		return (uint32)-1;

	uint32 name_len = (uint32)-1;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
		if (de->name[0] == 0 || de->inode_num != inode_num)
			continue;
		if (strncmp(de->name, ".", MAXLEN_FILENAME) == 0 || strncmp(de->name, "..", MAXLEN_FILENAME) == 0)
			continue;
		name_len = strlen(de->name);
		memmove(name, de->name, name_len + 1);
		break;
	}
	buffer_put(buf);
	return name_len;
}

/*
	在目录ip中寻找空闲槽位, 插入新的dentry
	如果成功插入则返回这个目录项的偏移量(还需要更新size)
	如果插入失败(没有空间/发生重名)返回-1
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_create(inode_t *ip, uint32 inode_num, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_create: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_create: not dir!");

	/* 名字不能为空, 也不能太长 (最后一个字节要留给'\0') */
	int name_len = strlen(name);
	if (name_len == 0 || name_len >= MAXLEN_FILENAME)
		return (uint32)-1;

	/* 目录的第一个block是在需要时才分配的 */
	if (ip->disk_info.index[0] == 0) {
		uint32 block_num = bitmap_alloc_block();
		if (block_num == (uint32)-1)
			return (uint32)-1;
		buffer_t *zero = buffer_get_zeroed(block_num); /* 旧数据会被当成有效目录项, 必须清零 (不必先读盘) */
		log_write(zero);
		buffer_put(zero);
		ip->disk_info.index[0] = block_num;
	}

	uint32 offset = (uint32)-1;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);

	/* 一次扫描同时完成: 重名检查 + 寻找第一个空闲槽位 */
	for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
		if (de->name[0] == 0) {
			if (offset == (uint32)-1)
				offset = (uint32)((uint8 *)de - buf->data);
		} else if (strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			buffer_put(buf);
			return (uint32)-1; /* 重名 */
		}
	}

	/* 没有空闲槽位 */
	if (offset == (uint32)-1) {
		buffer_put(buf);
		return (uint32)-1;
	}

	dentry_t *slot = (dentry_t *)(buf->data + offset);
	memset(slot, 0, sizeof(dentry_t));
	memmove(slot->name, name, name_len);
	slot->inode_num = inode_num;
	log_write(buf);
	buffer_put(buf);

	/* size是目录里已经使用的空间范围, index[0]/size可能变化了, 写回inode */
	if (offset + sizeof(dentry_t) > ip->disk_info.size)
		ip->disk_info.size = offset + sizeof(dentry_t);
	inode_rw(ip, true);
	return offset;
}

/*
	在目录ip下删除名称为name的dentry, 返回它的inode_num
	如果匹配失败或者遇到非法情况返回INVALID_INODE_NUM
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_delete(inode_t *ip, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_delete: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_delete: not dir!");

	if (ip->disk_info.index[0] == 0)
		return INVALID_INODE_NUM;

	uint32 inode_num = INVALID_INODE_NUM;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			inode_num = de->inode_num;
			memset(de, 0, sizeof(dentry_t)); /* 整个槽位清零, name[0] == 0 即空闲 */
			log_write(buf);
			break;
		}
	}
	buffer_put(buf);
	return inode_num;
}

/*
	向缓冲区[dst, dst + len)中填充有效的dentry (包括"."和"..")
	返回成功填充的数据量(字节), 总是sizeof(dentry_t)的整数倍
	注意: 调用者需持有ip->slk
*/
uint32 dentry_transmit(inode_t *ip, uint64 dst, uint32 len, bool is_user_dst)
{
	assert(sleeplock_holding(&ip->slk), "dentry_transmit: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_transmit: not dir!");

	if (ip->disk_info.index[0] == 0)
		return 0;

	uint32 total = 0;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
		if (de->name[0] == 0)
			continue;
		if (len - total < sizeof(dentry_t))
			break;

		if (is_user_dst) {
			if (uvm_copyout(myproc()->mm->pgtbl, dst + total, (uint64)de, sizeof(dentry_t)) < 0)
				break;
		} else
			memmove((void *)(dst + total), de, sizeof(dentry_t));
		total += sizeof(dentry_t);
	}
	buffer_put(buf);
	return total;
}

/* 输出目录中所有有效目录项的信息 (for debug) */
void dentry_print(inode_t *ip)
{
	assert(sleeplock_holding(&ip->slk), "dentry_print: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_print: not dir!");

	dentry_t *de;
	buffer_t *buf;

	if (ip->disk_info.index[0] == 0)
		panic("dentry_print: invalid index[0]!");
	
	printf("inode_num = %d, dentries:\n", ip->inode_num);

	buf = buffer_get(ip->disk_info.index[0]);
	for (de = (dentry_t*)(buf->data); de < (dentry_t*)(buf->data + BLOCK_SIZE); de++)
	{
		if (de->name[0] != 0) {
			printf("dentry: offset = %d, inode_num = %d, name = %s\n",
				(uint32)((uint8*)de - buf->data), de->inode_num, de->name);
		}
	}
	buffer_put(buf);

	printf("\n");
}

/*------------------从文件名到文件路径-----------------*/

/*
	Examples:
	get_element("a/bb/c", name) = "bb/c" + name = "a"
	get_element("///aa//bb", name) = "bb" + name = "aa"
	get_element("aaa", name) = "" + name = "aaa"
	get_element("", name) = NULL + name = ""
	get_element("//", name) = NULL + name = ""
	get_element("<60个字节以上的名字>/x", name) = "x" + name = "" (名字放不进目录项, 调用者当作失败)
*/
static char* get_element(char *path, char *name)
{
	/* 跳过前置的'/' */
    while (*path == '/')
		path++;

	/* 如果遇到末尾了则返回 */
    if (*path == 0) {
		name[0] = 0;
		return NULL;
	}

	/* 记录起点位置 */
    char *start = path;
    
	/* 推进path直到遇到'/'或者到达末尾 */
	while (*path != '/' && *path != 0)
        path++;

	/* 提取到的name的长度: 放不进目录项的名字(最长MAXLEN_FILENAME-1字节)返回空名字, 由调用者当作失败 */
    int len = path - start;
	if (len >= MAXLEN_FILENAME)
		len = 0;
	
	/* 设置name */
	memmove(name, start, len);
	name[len] = 0;

	/* 跳过后置的'/' */
    while (*path == '/') path++;

    return path;
}
/*
	根据文件路径(/A/B/C 或 ./B/C 或 ../B/C)查找对应inode(inode_B or inode_C)
	如果find_parent_inode == true, 返回父节点inode, name为下一级子节点的名字
	如果find_parent_inode == false, 返回子节点inode, name无意义
	如果失败返回NULL
*/
static inode_t* __path_to_inode(char *path, char *name, bool find_parent_inode)
{
	if (path == NULL || path[0] == 0)
		return NULL;

	/* 绝对路径从根目录开始, 相对路径从当前进程的工作目录开始 */
	inode_t *ip;
	if (path[0] == '/') {
		ip = inode_get(ROOT_INODE);
	} else {
		ip = proc_cwd_get();
		if (ip == NULL)
			return NULL;
	}
	inode_t *next;
	uint32 inode_num;

	/* 每次循环: name是当前要处理的一级名字, path指向剩余部分 */
	while ((path = get_element(path, name)) != NULL) {
		if (name[0] == 0) { /* 名字太长 */
			inode_put(ip);
			return NULL;
		}
		inode_lock(ip);

		/* 路径中间的节点必须是目录 */
		if (ip->disk_info.type != INODE_TYPE_DIR) {
			inode_unlock(ip);
			inode_put(ip);
			return NULL;
		}

		/* 要找父节点: 走到最后一级之前停下, name就是最后一级的名字 */
		if (find_parent_inode && *path == 0) {
			inode_unlock(ip);
			return ip;
		}

		inode_num = dentry_search(ip, name);
		if (inode_num == INVALID_INODE_NUM) {
			inode_unlock(ip);
			inode_put(ip);
			return NULL;
		}

		/* 先拿到下一级再释放当前这一级, 保证中间不会被别人删除 */
		next = inode_get(inode_num);
		inode_unlock(ip);
		inode_put(ip);
		ip = next;
	}

	/* 路径走完了。找父节点却没有任何一级名字(例如"/")说明失败 */
	if (find_parent_inode) {
		inode_put(ip);
		return NULL;
	}
	return ip;
}

/*
	基于path寻找inode
	失败返回NULL
*/
inode_t* path_to_inode(char *path)
{
	char name[MAXLEN_FILENAME];
	return __path_to_inode(path, name, false);
}

/* 
	基于path寻找inode->parent, 将inode->name放入name
	失败返回NULL, 同时name无效
*/
inode_t* path_to_parent_inode(char *path, char *name)
{
	return __path_to_inode(path, name, true);
}

/*
	将目录inode对应的绝对路径填入path中(缓冲区长度为len), 例如"/AAA/BBB"
	做法是从ip出发沿着".."目录项回溯到根节点, 每一步在父目录里反查自己的名字
	因此缓冲区是从后往前填充的, 成功返回偏移量(从path+offset开始是有效的字符串), 失败返回-1
	注意: 调用者不能持有ip->slk
*/
uint32 inode_to_path(inode_t *ip, char *path, uint32 len)
{
	char name[MAXLEN_FILENAME];
	uint32 offset = len;

	if (len < 2)
		return (uint32)-1;
	path[--offset] = 0;

	inode_t *cur = inode_dup(ip);
	while (cur->inode_num != ROOT_INODE) {
		/* 1. 通过".."找到父目录 */
		inode_lock(cur);
		uint32 parent_num = INVALID_INODE_NUM;
		if (cur->disk_info.type == INODE_TYPE_DIR)
			parent_num = dentry_search(cur, "..");
		inode_unlock(cur);
		if (parent_num == INVALID_INODE_NUM) {
			inode_put(cur);
			return (uint32)-1;
		}
		inode_t *parent = inode_get(parent_num);

		/* 2. 在父目录里反查cur的名字 */
		inode_lock(parent);
		uint32 name_len = dentry_search_2(parent, cur->inode_num, name);
		inode_unlock(parent);

		/* 3. 把"/名字"放在已有部分的前面 */
		if (name_len == (uint32)-1 || offset < name_len + 1) {
			inode_put(parent);
			inode_put(cur);
			return (uint32)-1;
		}
		offset -= name_len;
		memmove(path + offset, name, name_len);
		path[--offset] = '/';

		inode_put(cur);
		cur = parent;
	}
	inode_put(cur);

	/* 根目录本身的路径是"/" */
	if (offset == len - 1)
		path[--offset] = '/';
	return offset;
}

/*
	基于path创建新的inode (普通文件/目录/设备文件)
	做法: 找到父目录 -> 检查重名 -> 申请inode -> (目录需要初始化"."和"..") -> 在父目录里增加目录项
	成功返回inode(引用数+1, 未加锁), 失败返回NULL
*/
inode_t* path_create_inode(char *path, uint16 type, uint16 major, uint16 minor)
{
	char name[MAXLEN_FILENAME];
	inode_t *parent = path_to_parent_inode(path, name);
	if (parent == NULL)
		return NULL;

	inode_lock(parent);
	/* nlink == 0: 目录已经被删除, 只是还有人引用它(例如是某个进程的工作目录), 不能再往里加东西 */
	if (parent->disk_info.type != INODE_TYPE_DIR || parent->disk_info.nlink == 0 ||
		strncmp(name, ".", MAXLEN_FILENAME) == 0 || strncmp(name, "..", MAXLEN_FILENAME) == 0 ||
		dentry_search(parent, name) != INVALID_INODE_NUM) {
		inode_unlock(parent);
		inode_put(parent);
		return NULL;
	}

	inode_t *ip = inode_create(type, major, minor);
	if (ip == NULL) {
		inode_unlock(parent);
		inode_put(parent);
		return NULL;
	}

	bool ok = true;

	/* 新目录在对外可见之前先写好"."和".." */
	if (type == INODE_TYPE_DIR) {
		inode_lock(ip);
		ip->disk_info.nlink = 2; /* 父目录中的目录项 + 自己的"." */
		ok = dentry_create(ip, ip->inode_num, ".") != (uint32)-1 &&
			dentry_create(ip, parent->inode_num, "..") != (uint32)-1;
		inode_unlock(ip);
	}

	if (ok)
		ok = dentry_create(parent, ip->inode_num, name) != (uint32)-1;

	if (!ok) {
		/* 回滚: 没有任何目录项指向它, nlink归零后inode_put会把它彻底删除 */
		inode_lock(ip);
		ip->disk_info.nlink = 0;
		inode_rw(ip, true);
		inode_unlock(ip);
		inode_put(ip);
		ip = NULL;
	}

	inode_unlock(parent);
	inode_put(parent);
	return ip;
}

/*
	构建文件硬链接 (new_path 指向 old_path 指向的 inode)
	核心操作包括 nlink++ 和 dentry_create()
	注意: old_path指向的inode不能是目录类型的 (否则目录树会出现环)
	成功返回0, 失败返回-1
*/
uint32 path_link(char *old_path, char *new_path)
{
	char name[MAXLEN_FILENAME];

	inode_t *ip = path_to_inode(old_path);
	if (ip == NULL)
		return (uint32)-1;

	/* step-1: nlink++ */
	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DIR) {
		inode_unlock(ip);
		inode_put(ip);
		return (uint32)-1;
	}
	ip->disk_info.nlink++;
	inode_rw(ip, true);
	inode_unlock(ip);

	/* step-2: 在new_path的父目录中增加目录项 */
	bool ok = false;
	inode_t *parent = path_to_parent_inode(new_path, name);
	if (parent != NULL) {
		inode_lock(parent);
		if (parent->disk_info.type == INODE_TYPE_DIR && parent->disk_info.nlink != 0 &&
			strncmp(name, ".", MAXLEN_FILENAME) != 0 && strncmp(name, "..", MAXLEN_FILENAME) != 0)
			ok = dentry_create(parent, ip->inode_num, name) != (uint32)-1;
		inode_unlock(parent);
		inode_put(parent);
	}

	/* 失败则撤销nlink++ */
	if (!ok) {
		inode_lock(ip);
		ip->disk_info.nlink--;
		inode_rw(ip, true);
		inode_unlock(ip);
	}
	inode_put(ip);
	return ok ? 0 : (uint32)-1;
}

/*
	解除文件硬链接: 删除目录项, nlink--
	当nlink减到0且没有人再使用这个inode时, inode_put会自动释放它占用的磁盘资源
	不允许删除"."和".."以及非空目录
	成功返回0, 失败返回-1
*/
uint32 path_unlink(char *path)
{
	char name[MAXLEN_FILENAME];

	inode_t *parent = path_to_parent_inode(path, name);
	if (parent == NULL)
		return (uint32)-1;

	if (strncmp(name, ".", MAXLEN_FILENAME) == 0 || strncmp(name, "..", MAXLEN_FILENAME) == 0) {
		inode_put(parent);
		return (uint32)-1;
	}

	/* 加锁顺序: 先父目录, 再子节点 */
	inode_lock(parent);
	uint32 inode_num = parent->disk_info.type == INODE_TYPE_DIR ? dentry_search(parent, name) : INVALID_INODE_NUM;
	if (inode_num == INVALID_INODE_NUM) {
		inode_unlock(parent);
		inode_put(parent);
		return (uint32)-1;
	}

	inode_t *ip = inode_get(inode_num);
	inode_lock(ip);

	/* 目录必须是空的: 除了"."和".."以外没有其他有效目录项 */
	if (ip->disk_info.type == INODE_TYPE_DIR) {
		uint32 count = 0;
		if (ip->disk_info.index[0] != 0) {
			buffer_t *buf = buffer_get(ip->disk_info.index[0]);
			for (dentry_t *de = (dentry_t *)buf->data; de < (dentry_t *)(buf->data + BLOCK_SIZE); de++) {
				if (de->name[0] != 0)
					count++;
			}
			buffer_put(buf);
		}
		if (count > 2) {
			inode_unlock(ip);
			inode_unlock(parent);
			inode_put(ip);
			inode_put(parent);
			return (uint32)-1;
		}
	}

	dentry_delete(parent, name);
	if (ip->disk_info.type == INODE_TYPE_DIR)
		ip->disk_info.nlink = 0; /* 目录只有一个名字(其余的链接是它自己的"."), 删除后无法再被访问 */
	else
		ip->disk_info.nlink--;
	inode_rw(ip, true);

	inode_unlock(ip);
	inode_unlock(parent);
	inode_put(ip);     /* nlink == 0 且这是最后一个引用时, 在这里释放磁盘资源 */
	inode_put(parent);
	return 0;
}
