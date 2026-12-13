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


/* 在目录块中查找名为name的目录项, 找不到返回NULL */
static dentry_t *find_entry(buffer_t *buf, char *name)
{
	dentry_t *de = (dentry_t *)buf->data;

	for (uint32 i = 0; i < DENTRY_PER_BLOCK; i++, de++)
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0)
			return de;
	return NULL;
}

/*----------------dentry的查找、增加、删除操作-----------------*/

/*
	在目录ip中查找是否存在名字为name的目录项
	如果找到了返回目录项中存储的inode_num
	如果没找到返回INVALID_INODE_NUM
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_search(inode_t *ip, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_search: slk");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_search: not dir");

	/* 刚创建的目录还没有数据块 */
	if (ip->disk_info.index[0] == 0)
		return INVALID_INODE_NUM;

	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	dentry_t *de = find_entry(buf, name);
	uint32 inode_num = de != NULL ? de->inode_num : INVALID_INODE_NUM;
	buffer_put(buf);

	return inode_num;
}

/*
	在目录ip中查找是否存在序号为inode_num的目录项
	如果存在则将它的名字拷贝到name, 返回name_len
	如果不存在则返回-1
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_search_2(inode_t *ip, uint32 inode_num, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_search_2: slk");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_search_2: not dir");

	if (ip->disk_info.index[0] == 0)
		return -1;

	uint32 name_len = -1;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	dentry_t *de = (dentry_t *)buf->data;
	for (uint32 i = 0; i < DENTRY_PER_BLOCK; i++, de++) {
		if (de->name[0] == 0 || de->inode_num != inode_num)
			continue;
		/* "."和".."不是这个inode在父目录中的名字 */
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
	assert(sleeplock_holding(&ip->slk), "dentry_create: slk");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_create: not dir");

	int len = strlen(name);
	if (len == 0 || len >= MAXLEN_FILENAME)
		return -1;
	if (dentry_search(ip, name) != INVALID_INODE_NUM)
		return -1;

	/* 第一个目录项: 申请目录块, 必须清零 (name[0]==0代表空槽位) */
	bool new_block = (ip->disk_info.index[0] == 0);
	if (new_block) {
		uint32 block_num = bitmap_alloc_block();
		if (block_num == (uint32)-1)
			return -1;
		ip->disk_info.index[0] = block_num;
	}

	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	if (new_block)
		memset(buf->data, 0, BLOCK_SIZE);

	uint32 offset = -1;
	dentry_t *de = (dentry_t *)buf->data;
	for (uint32 i = 0; i < DENTRY_PER_BLOCK; i++, de++) {
		if (de->name[0] != 0)
			continue;
		memset(de, 0, sizeof(dentry_t));
		memmove(de->name, name, len);
		de->inode_num = inode_num;
		offset = i * sizeof(dentry_t);
		buffer_write(buf);
		break;
	}
	buffer_put(buf);

	if (offset != (uint32)-1) {
		ip->disk_info.size += sizeof(dentry_t);
		inode_rw(ip, true);
	}
	return offset;
}

/*
	在目录ip下删除名称为name的dentry, 返回它的inode_num
	如果匹配失败或者遇到非法情况返回INVALID_INODE_NUM
	注意: 调用者需要持有ip->slk
*/
uint32 dentry_delete(inode_t *ip, char *name)
{
	assert(sleeplock_holding(&ip->slk), "dentry_delete: slk");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_delete: not dir");

	/* "."和".."是目录结构的一部分, 不允许删除 */
	if (strncmp(name, ".", MAXLEN_FILENAME) == 0 || strncmp(name, "..", MAXLEN_FILENAME) == 0)
		return INVALID_INODE_NUM;
	if (ip->disk_info.index[0] == 0)
		return INVALID_INODE_NUM;

	uint32 inode_num = INVALID_INODE_NUM;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	dentry_t *de = find_entry(buf, name);
	if (de != NULL) {
		inode_num = de->inode_num;
		memset(de, 0, sizeof(dentry_t));
		buffer_write(buf);
	}
	buffer_put(buf);

	if (inode_num != INVALID_INODE_NUM) {
		ip->disk_info.size -= sizeof(dentry_t);
		inode_rw(ip, true);
	}
	return inode_num;
}

/*
	向缓冲区[dst, dst + len)中填充有效的dentry
	返回成功填充的数据量(字节)
	注意: 调用者需持有ip->slk
*/
uint32 dentry_transmit(inode_t *ip, uint64 dst, uint32 len, bool is_user_dst)
{
	assert(sleeplock_holding(&ip->slk), "dentry_transmit: slk");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_transmit: not dir");

	if (ip->disk_info.index[0] == 0)
		return 0;

	uint32 done = 0;
	buffer_t *buf = buffer_get(ip->disk_info.index[0]);
	dentry_t *de = (dentry_t *)buf->data;
	for (uint32 i = 0; i < DENTRY_PER_BLOCK && done + sizeof(dentry_t) <= len; i++, de++) {
		if (de->name[0] == 0)
			continue;
		/* 只传有效项, 在目标缓冲区里紧密排列 */
		if (is_user_dst)
			uvm_copyout(myproc()->pgtbl, dst + done, (uint64)de, sizeof(dentry_t));
		else
			memmove((void *)(dst + done), de, sizeof(dentry_t));
		done += sizeof(dentry_t);
	}
	buffer_put(buf);

	return done;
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

	/* 提取到的name的长度 */
    int len = path - start;
	len = MIN(len, MAXLEN_FILENAME-1);
	
	/* 设置name */
	memmove(name, start, len);
	name[len] = 0;

	/* 跳过后置的'/' */
    while (*path == '/') path++;

    return path;
}
/*
	根据文件路径(/A/B/C)查找对应inode(inode_B or inode_C)
	如果find_parent_inode == true, 返回父节点inode, name为下一级子节点的名字
	如果find_parent_inode == false, 返回子节点inode, name无意义
	如果失败返回NULL
*/
static inode_t* __path_to_inode(char *path, char *name, bool find_parent_inode)
{
	if (path == NULL || path[0] == '\0')
		return NULL;

	/* 绝对路径从根目录出发, 相对路径从当前进程的工作目录出发 */
	inode_t *ip;
	if (path[0] == '/') {
		ip = inode_get(ROOT_INODE);
	} else {
		if (myproc()->cwd == NULL)
			return NULL;
		ip = inode_dup(myproc()->cwd);
	}

	while ((path = get_element(path, name)) != NULL) {
		inode_lock(ip);
		if (ip->disk_info.type != INODE_TYPE_DIR)
			goto fail;

		/* name已经是最后一级: 当前ip就是父节点 */
		if (find_parent_inode && *path == '\0') {
			inode_unlock(ip);
			return ip;
		}

		uint32 inode_num = dentry_search(ip, name);
		if (inode_num == INVALID_INODE_NUM)
			goto fail;

		/*
			先拿到子节点的引用, 再放开父节点
			一次只持有一把inode锁, 遇到"."和".."也不会死锁
		*/
		inode_t *next = inode_get(inode_num);
		inode_unlock(ip);
		inode_put(ip);
		ip = next;
	}

	/* 根目录没有父节点 */
	if (find_parent_inode) {
		inode_put(ip);
		return NULL;
	}
	return ip;

fail:
	inode_unlock(ip);
	inode_put(ip);
	return NULL;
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
	将inode对应的完整路径填入path中(缓冲区长度为len)
	成功返回偏移量(从path+offset开始有效), 失败返回-1
*/
uint32 inode_to_path(inode_t *ip, char *path, uint32 len)
{
	if (ip == NULL || len < 2)
		return -1;

	/* 从后往前填: 先放结束符, 再一级级地在前面接上 "/name" */
	uint32 pos = len - 1;
	path[pos] = 0;

	inode_t *cur = inode_dup(ip);
	while (cur->inode_num != ROOT_INODE) {
		inode_lock(cur);
		uint32 parent_num = dentry_search(cur, "..");
		inode_unlock(cur);
		if (parent_num == INVALID_INODE_NUM)
			goto fail;

		char name[MAXLEN_FILENAME];
		inode_t *parent = inode_get(parent_num);
		inode_lock(parent);
		uint32 name_len = dentry_search_2(parent, cur->inode_num, name);
		inode_unlock(parent);
		inode_put(cur);
		cur = parent;

		/* name_len == -1: 目录已经被删除 */
		if (name_len == (uint32)-1 || name_len + 1 > pos)
			goto fail;
		pos -= name_len;
		memmove(path + pos, name, name_len);
		path[--pos] = '/';
	}
	inode_put(cur);

	if (pos == len - 1) /* 根目录自身 */
		path[--pos] = '/';
	return pos;

fail:
	inode_put(cur);
	return -1;
}

/*
	基于path创建新的inode
	成功返回inode, 失败返回NULL
*/
inode_t* path_create_inode(char *path, uint16 type, uint16 major, uint16 minor)
{
	char name[MAXLEN_FILENAME];
	inode_t *parent = path_to_parent_inode(path, name);
	if (parent == NULL)
		return NULL;

	inode_t *ip = NULL;
	inode_lock(parent);

	/* 父目录可能已被删除(但仍被某个进程当作cwd持有); 同名项已存在也不能创建 */
	if (parent->disk_info.nlink == 0 || dentry_search(parent, name) != INVALID_INODE_NUM)
		goto out;

	ip = inode_create(type, major, minor);
	if (ip == NULL)
		goto out;

	inode_lock(ip);
	bool ok = true;
	if (type == INODE_TYPE_DIR)
		ok = dentry_create(ip, ip->inode_num, ".") != (uint32)-1 &&
			dentry_create(ip, parent->inode_num, "..") != (uint32)-1;
	if (ok)
		ok = dentry_create(parent, ip->inode_num, name) != (uint32)-1;

	if (!ok) {
		ip->disk_info.nlink = 0;
		inode_rw(ip, true);
	} else if (type == INODE_TYPE_DIR) {
		/* 子目录的".."指向父目录 */
		parent->disk_info.nlink++;
		inode_rw(parent, true);
	}
	inode_unlock(ip);

	if (!ok) {
		inode_put(ip); /* nlink == 0, 这里会回收 */
		ip = NULL;
	}

out:
	inode_unlock(parent);
	inode_put(parent);
	return ip;
}

/*
	构建文件硬链接 (new_path 指向 old_path 指向的 inode)
	核心操作包括 nlink++ 和 dentry_create()
	注意: old_path指向的inode不能是目录类型的
	成功返回0, 失败返回-1
*/
uint32 path_link(char *old_path, char *new_path)
{
	inode_t *ip = path_to_inode(old_path);
	if (ip == NULL)
		return -1;

	/* 先增加nlink再建目录项, 期间即使old_path被unlink, inode也不会消失 */
	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DIR || ip->disk_info.nlink == 0) {
		inode_unlock(ip);
		inode_put(ip);
		return -1;
	}
	ip->disk_info.nlink++;
	inode_rw(ip, true);
	inode_unlock(ip);

	uint32 ret = -1;
	char name[MAXLEN_FILENAME];
	inode_t *parent = path_to_parent_inode(new_path, name);
	if (parent != NULL) {
		inode_lock(parent);
		if (parent->disk_info.nlink > 0 && dentry_create(parent, ip->inode_num, name) != (uint32)-1)
			ret = 0;
		inode_unlock(parent);
		inode_put(parent);
	}

	if (ret != 0) { /* 回退 */
		inode_lock(ip);
		ip->disk_info.nlink--;
		inode_rw(ip, true);
		inode_unlock(ip);
	}
	inode_put(ip);
	return ret;
}

/*
	解除文件硬链接
	成功返回0, 失败返回-1
*/
uint32 path_unlink(char *path)
{
	char name[MAXLEN_FILENAME];
	inode_t *parent = path_to_parent_inode(path, name);
	if (parent == NULL)
		return -1;

	/* "."和".."不能解除链接 */
	if (strncmp(name, ".", MAXLEN_FILENAME) == 0 || strncmp(name, "..", MAXLEN_FILENAME) == 0) {
		inode_put(parent);
		return -1;
	}

	uint32 ret = -1;
	inode_lock(parent);
	uint32 inode_num = dentry_search(parent, name);
	if (inode_num == INVALID_INODE_NUM) {
		inode_unlock(parent);
		inode_put(parent);
		return -1;
	}

	/* 上锁顺序固定为先父后子 */
	inode_t *ip = inode_get(inode_num);
	inode_lock(ip);
	bool is_dir = (ip->disk_info.type == INODE_TYPE_DIR);

	/* 只允许删除空目录(只剩"."和"..") */
	if (!is_dir || ip->disk_info.size <= 2 * sizeof(dentry_t)) {
		dentry_delete(parent, name);
		if (is_dir) {
			parent->disk_info.nlink--;
			inode_rw(parent, true);
		}
		ip->disk_info.nlink--;
		inode_rw(ip, true);
		ret = 0;
	}

	inode_unlock(ip);
	inode_unlock(parent);
	inode_put(ip); /* nlink减到0且无人使用时在这里回收 */
	inode_put(parent);
	return ret;
}