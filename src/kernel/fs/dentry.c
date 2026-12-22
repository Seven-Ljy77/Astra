/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab8 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

/*
	目录的布局 (Astra拓展: 目录可以占多个块)
	目录的数据是一串定长的dentry, 通过inode的index[]找到各个块, 与普通文件相同 (直接块和间接块都可以用)
	BLOCK_SIZE是sizeof(dentry_t)的整数倍, 所以目录项不会跨块

	INODE_TYPE_DATA要求数据之间没有空隙, 但目录做不到这一点(删除目录项很常见)
	因此, ip->size代表目录里用到过的范围: 前COUNT_BLOCKS(size)个块都已分配(没有空洞),
	其中name[0] == 0的槽位是空闲的; 删除不缩小目录, 空出的槽位留给以后创建的目录项
*/

/* 依次访问目录[0, size)中的每个槽位; 同一时刻只持有一个buffer */
typedef struct dir_iter {
	inode_t *ip;
	uint32 next;     /* 下一个槽位在目录中的偏移 */
	buffer_t *buf;   /* 当前槽位所在的块 */
} dir_iter_t;

static void dir_end(dir_iter_t *it)
{
	if (it->buf != NULL) {
		buffer_put(it->buf);
		it->buf = NULL;
	}
}

/*
	返回下一个槽位(指向buffer内部), 它在目录中的偏移是 it->next - sizeof(dentry_t)
	走到末尾返回NULL (此时已经释放buffer); 提前结束遍历的调用者要自己调用dir_end
*/
static dentry_t *dir_next(dir_iter_t *it)
{
	if (it->next >= it->ip->disk_info.size) {
		dir_end(it);
		return NULL;
	}
	if (it->next % BLOCK_SIZE == 0) {
		dir_end(it);
		uint32 block_num = inode_data_block(it->ip, it->next / BLOCK_SIZE, false);
		if (block_num == (uint32)-1)
			return NULL;
		it->buf = buffer_get(block_num);
	}
	dentry_t *de = (dentry_t *)(it->buf->data + it->next % BLOCK_SIZE);
	it->next += sizeof(dentry_t);
	return de;
}

/*
	Astra拓展: 名字空间锁
	只有unlink和rename会拿着一个inode锁去等另一个已经公开的inode (父目录和子节点, rename还有
	两个父目录), 它们都先拿这把锁, 所以任何时刻最多一个执行流这样做, 加锁顺序不会形成环。
	其余路径不受影响: 查找和读写一次只锁一个inode; 创建虽然拿着父目录锁新inode的锁,
	但新inode还没有目录项指向它, 不会有别人持有。
*/
static sleeplock_t lk_namespace;

void dentry_init()
{
	sleeplock_init(&lk_namespace, "namespace");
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
	assert(sleeplock_holding(&ip->slk), "dentry_search: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_search: not dir!");

	uint32 inode_num = INVALID_INODE_NUM;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			inode_num = de->inode_num;
			break;
		}
	}
	dir_end(&it);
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

	uint32 name_len = (uint32)-1;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] == 0 || de->inode_num != inode_num)
			continue;
		if (strncmp(de->name, ".", MAXLEN_FILENAME) == 0 || strncmp(de->name, "..", MAXLEN_FILENAME) == 0)
			continue;
		name_len = strlen(de->name);
		memmove(name, de->name, name_len + 1);
		break;
	}
	dir_end(&it);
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

	/* 一次扫描同时完成: 重名检查 + 寻找第一个空闲槽位 */
	uint32 offset = (uint32)-1;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] == 0) {
			if (offset == (uint32)-1)
				offset = it.next - sizeof(dentry_t);
		} else if (strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			dir_end(&it);
			return (uint32)-1; /* 重名 */
		}
	}

	/* 中间没有空闲槽位: 接在末尾 */
	if (offset == (uint32)-1)
		offset = ip->disk_info.size;

	/*
		槽位所在的块还没有时在这里分配 (新块已清零, 旧数据不会被当成目录项)
		分配数据块可能失败于索引块分配之后, 所以失败时也要写回inode, 让索引块不成为泄漏的块
	*/
	uint32 block_num = inode_data_block(ip, offset / BLOCK_SIZE, true);
	if (block_num == (uint32)-1) {
		inode_rw(ip, true);
		return (uint32)-1;
	}

	buffer_t *buf = buffer_get(block_num);
	dentry_t *slot = (dentry_t *)(buf->data + offset % BLOCK_SIZE);
	memset(slot, 0, sizeof(dentry_t));
	memmove(slot->name, name, name_len);
	slot->inode_num = inode_num;
	log_write(buf);
	buffer_put(buf);

	/* index[]和size可能变化了, 写回inode */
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

	uint32 inode_num = INVALID_INODE_NUM;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			inode_num = de->inode_num;
			memset(de, 0, sizeof(dentry_t)); /* 整个槽位清零, name[0] == 0 即空闲 */
			log_write(it.buf);
			break;
		}
	}
	dir_end(&it);
	return inode_num;
}

/*
	Astra拓展: 把名为name的目录项改为指向inode_num (原地修改, 不需要新的空间, 所以不会失败于磁盘满)
	调用者保证目录项存在, 并持有ip->slk
*/
static void dentry_replace(inode_t *ip, char *name, uint32 inode_num)
{
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] != 0 && strncmp(de->name, name, MAXLEN_FILENAME) == 0) {
			de->inode_num = inode_num;
			log_write(it.buf);
			break;
		}
	}
	dir_end(&it);
}

/* 目录里除了"."和".."以外是否还有目录项 (注意: 调用者需要持有ip->slk) */
static bool dentry_is_empty(inode_t *ip)
{
	uint32 count = 0;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] != 0)
			count++;
	}
	return count <= 2;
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

	uint32 total = 0;
	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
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
	dir_end(&it);
	return total;
}

/* 输出目录中所有有效目录项的信息 (for debug) */
void dentry_print(inode_t *ip)
{
	assert(sleeplock_holding(&ip->slk), "dentry_print: slk!");
	assert(ip->disk_info.type == INODE_TYPE_DIR, "dentry_print: not dir!");

	if (ip->disk_info.index[0] == 0)
		panic("dentry_print: invalid index[0]!");
	
	printf("inode_num = %d, dentries:\n", ip->inode_num);

	dir_iter_t it = {.ip = ip};
	dentry_t *de;
	while ((de = dir_next(&it)) != NULL) {
		if (de->name[0] != 0) {
			printf("dentry: offset = %d, inode_num = %d, name = %s\n",
				(uint32)(it.next - sizeof(dentry_t)), de->inode_num, de->name);
		}
	}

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

		/* 已删除的目录(仍被当作工作目录)的'..'可能指向已经释放甚至挪作他用的inode, 不能再跟随 */
		if (ip->disk_info.nlink == 0 && strncmp(name, "..", MAXLEN_FILENAME) == 0)
			inode_num = INVALID_INODE_NUM;
		else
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
		uint32 parent_num = INVALID_INODE_NUM; // 已删除的目录没有路径: 它的".."可能已经失效
		if (cur->disk_info.type == INODE_TYPE_DIR && cur->disk_info.nlink != 0)
			parent_num = dentry_search(cur, "..");
		inode_unlock(cur);
		if (parent_num == INVALID_INODE_NUM) {
			inode_put(cur);
			return (uint32)-1;
		}
		inode_t *parent = inode_get(parent_num);

		/* 2. 在父目录里反查cur的名字 */
		inode_lock(parent);
		uint32 name_len = parent->disk_info.type == INODE_TYPE_DIR ?
			dentry_search_2(parent, cur->inode_num, name) : (uint32)-1;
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

	/* step-1: nlink++ (它在磁盘上只有16位, 溢出后会被当成没有名字的文件删掉) */
	inode_lock(ip);
	if (ip->disk_info.type == INODE_TYPE_DIR || ip->disk_info.nlink >= MAX_NLINK) {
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

	/* 加锁顺序: 名字空间锁, 父目录, 子节点 */
	sleeplock_acquire(&lk_namespace);
	inode_lock(parent);
	uint32 inode_num = parent->disk_info.type == INODE_TYPE_DIR ? dentry_search(parent, name) : INVALID_INODE_NUM;
	if (inode_num == INVALID_INODE_NUM) {
		inode_unlock(parent);
		sleeplock_release(&lk_namespace);
		inode_put(parent);
		return (uint32)-1;
	}

	inode_t *ip = inode_get(inode_num);
	inode_lock(ip);

	/* 目录必须是空的 */
	if (ip->disk_info.type == INODE_TYPE_DIR && !dentry_is_empty(ip)) {
		inode_unlock(ip);
		inode_unlock(parent);
		sleeplock_release(&lk_namespace);
		inode_put(ip);
		inode_put(parent);
		return (uint32)-1;
	}

	dentry_delete(parent, name);
	if (ip->disk_info.type == INODE_TYPE_DIR)
		ip->disk_info.nlink = 0; /* 目录只有一个名字(其余的链接是它自己的"."), 删除后无法再被访问 */
	else
		ip->disk_info.nlink--;
	inode_rw(ip, true);

	inode_unlock(ip);
	inode_unlock(parent);
	sleeplock_release(&lk_namespace);
	inode_put(ip);     /* nlink == 0 且这是最后一个引用时, 在这里释放磁盘资源 */
	inode_put(parent);
	return 0;
}

/* "."和".."不能作为rename的源或目标 */
static bool is_dot_name(char *name)
{
	return strncmp(name, ".", MAXLEN_FILENAME) == 0 || strncmp(name, "..", MAXLEN_FILENAME) == 0;
}

/*
	Astra拓展: 把old_path改名为new_path; new_path已经存在时被替换
	整个过程在调用者的一个文件系统操作(事务)里, 并且一直持有两个父目录的锁, 所以:
	  - 断电后要么全部生效, 要么完全没有发生
	  - 别的进程查找new_path时, 只能看到旧文件或新文件, 不会看到"不存在"
	不支持目录(源或目标是目录都失败)。源和目标是同一个文件时什么也不做, 返回成功
	成功返回0, 失败返回-1, 失败时目录内容不变
*/
uint32 path_rename(char *old_path, char *new_path)
{
	char old_name[MAXLEN_FILENAME], new_name[MAXLEN_FILENAME];
	uint32 ret = (uint32)-1;

	inode_t *old_dir = path_to_parent_inode(old_path, old_name);
	if (old_dir == NULL)
		return (uint32)-1;
	inode_t *new_dir = path_to_parent_inode(new_path, new_name);
	if (new_dir == NULL) {
		inode_put(old_dir);
		return (uint32)-1;
	}
	inode_t *ip = NULL, *target = NULL;
	bool same_dir = old_dir == new_dir;

	sleeplock_acquire(&lk_namespace);
	inode_lock(old_dir);
	if (!same_dir)
		inode_lock(new_dir);

	if (is_dot_name(old_name) || is_dot_name(new_name))
		goto out;
	/* nlink == 0: 目录已经被删除, 不能再往里加东西 */
	if (old_dir->disk_info.type != INODE_TYPE_DIR || new_dir->disk_info.type != INODE_TYPE_DIR ||
		new_dir->disk_info.nlink == 0)
		goto out;

	uint32 inum = dentry_search(old_dir, old_name);
	uint32 target_inum = dentry_search(new_dir, new_name);
	if (inum == INVALID_INODE_NUM)
		goto out;
	/* 源或目标是两个父目录之一: 一定是目录, 而且它的锁已经在手里, 不能再锁 */
	if (inum == old_dir->inode_num || inum == new_dir->inode_num ||
		target_inum == old_dir->inode_num || target_inum == new_dir->inode_num)
		goto out;

	ip = inode_get(inum);
	inode_lock(ip);
	bool is_dir = ip->disk_info.type == INODE_TYPE_DIR;
	inode_unlock(ip);
	if (is_dir)
		goto out;
	if (target_inum == inum) {
		ret = 0; /* 同一个文件: POSIX规定两个名字都保留 */
		goto out;
	}

	if (target_inum != INVALID_INODE_NUM) {
		target = inode_get(target_inum);
		inode_lock(target);
		if (target->disk_info.type == INODE_TYPE_DIR) {
			inode_unlock(target);
			goto out;
		}
		dentry_replace(new_dir, new_name, inum);
		target->disk_info.nlink--;
		inode_rw(target, true);
		inode_unlock(target);
	} else if (dentry_create(new_dir, inum, new_name) == (uint32)-1) {
		goto out; /* 名字不合法或磁盘满: 什么都还没改 */
	}

	/* 源文件多了一个名字又少了一个名字, nlink不变 */
	dentry_delete(old_dir, old_name);
	ret = 0;

out:
	if (!same_dir)
		inode_unlock(new_dir);
	inode_unlock(old_dir);
	sleeplock_release(&lk_namespace);
	if (ip != NULL)
		inode_put(ip);
	if (target != NULL)
		inode_put(target); /* nlink == 0 且没有别人打开时, 在这里释放磁盘资源 */
	inode_put(new_dir);
	inode_put(old_dir);
	return ret;
}
