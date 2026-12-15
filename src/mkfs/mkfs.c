/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab7 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <assert.h>
#include <sys/types.h>
#include "mkfs.h"

static int disk_fd;                 // 磁盘映像的文件描述符
static super_block_t sb;            // 超级块
static int global_inode_num = 0;    // 全局的inode_num
static int global_block_num = 0;    // 全局的block_num

static char bitmap_buf[BLOCK_SIZE]; // bitmap区域的读写缓冲 供block_alloc和inode_alloc使用
static char inode_buf[BLOCK_SIZE];  // inode区域的读写缓冲 供inode_rw使用
static char data_buf[BLOCK_SIZE];   // data区的读写缓冲 block_rw使用

/*-------------------------关于小端序-------------------------*/

// 转换成小端序
unsigned short xshort(unsigned short x)
{
    unsigned short y;
    unsigned char* a = (unsigned char*)&y;
    a[0] = x;
    a[1] = x >> 8;
    return y;
}

// 转换成小端序
unsigned int xint(unsigned int x)
{
    unsigned int y;
    unsigned char* a = (unsigned char*)&y;
    a[0] = x;
    a[1] = x >> 8;
    a[2] = x >> 16;
    a[3] = x >> 24;
    return y;
}

/*-------------------------磁盘区域读写能力-------------------------*/

/* 读取/写回1个block */
void block_rw(unsigned int block_num, void *buf, bool write_it)
{
    if (lseek(disk_fd, BLOCK_SIZE * block_num, 0) != BLOCK_SIZE * block_num) {
        perror("lseek");
        exit(1);
    }

    if (write_it) {
        if (write(disk_fd, buf, BLOCK_SIZE) != BLOCK_SIZE) {
            perror("write");
            exit(1);
        }
    } else {
        if (read(disk_fd, buf, BLOCK_SIZE) != BLOCK_SIZE) {
            perror("read");
            exit(1);
        }
    }
}

/* 读取/写回1个inode */
void inode_rw(unsigned int inode_num, inode_disk_t *ip, bool write_it)
{
    unsigned int block_num = sb.inode_firstblock + inode_num / INODE_PER_BLOCK;
    unsigned int byte_offset = (inode_num % INODE_PER_BLOCK) * sizeof(inode_disk_t);
    
    if (write_it) {
        block_rw(block_num, inode_buf, false);
        memcpy(inode_buf + byte_offset, ip, sizeof(inode_disk_t));
        block_rw(block_num, inode_buf, true);
    } else {
        block_rw(block_num, inode_buf, false);
        memcpy(ip, inode_buf + byte_offset, sizeof(inode_disk_t));
    }
}

/* 从磁盘中申请1个空闲的data block */
unsigned int block_alloc()
{
    unsigned int block_num, byte_offset, bit_offset;
    
    block_num = sb.data_bitmap_firstblock + global_block_num / BIT_PER_BLOCK;
    bit_offset = global_block_num % BIT_PER_BLOCK;
    byte_offset = bit_offset / BIT_PER_BYTE;
    bit_offset = bit_offset % BIT_PER_BYTE;

    block_rw(block_num, bitmap_buf, false);
    bitmap_buf[byte_offset] |= (1 << bit_offset);
    block_rw(block_num, bitmap_buf, true);

    return sb.data_firstblock + global_block_num++;
}

/* 从磁盘中申请1个空闲inode */
unsigned int inode_alloc()
{
    unsigned int block_num, byte_offset, bit_offset;
    
    block_num = sb.inode_bitmap_firstblock + global_inode_num / BIT_PER_BLOCK;
    bit_offset = global_inode_num % BIT_PER_BLOCK;
    byte_offset = bit_offset / BIT_PER_BYTE;
    bit_offset = bit_offset % BIT_PER_BYTE;

    block_rw(block_num, bitmap_buf, false);
    bitmap_buf[byte_offset] |= (1 << bit_offset);
    block_rw(block_num, bitmap_buf, true);

    return global_inode_num++;
}

/*-------------------------inode精细化管理-------------------------*/

/* inode初始化 */
void inode_init(inode_disk_t *ip, short type, short major, short minor)
{
    ip->type = type;
    ip->major = major;
    ip->minor = minor;
    ip->nlink = 1;
    ip->size = 0;
    for (int i = 0; i < 13; i++)
        ip->index[i] = 0;
}

/*
    文件的第i个block存放在哪里: 前10个是直接映射, 之后用一级间接映射 (与内核inode.c的布局一致)
    alloc为真时顺带申请 (索引块申请后清零); 二级间接映射对磁盘映像里的文件用不到, 不支持
*/
static unsigned int file_block(inode_disk_t *ip, unsigned int i, bool alloc)
{
    if (i < INODE_BLOCK_INDEX_1) {
        if (alloc)
            ip->index[i] = block_alloc();
        return ip->index[i];
    }
    if (i >= INODE_BLOCK_INDEX_2) {
        fprintf(stderr, "mkfs: file too large (at most %d blocks)\n", INODE_BLOCK_INDEX_2);
        exit(1);
    }
    unsigned int off = i - INODE_BLOCK_INDEX_1;
    unsigned int *slot = &ip->index[INODE_INDEX_1 + off / (BLOCK_SIZE / 4)];
    unsigned int entries[BLOCK_SIZE / 4];
    if (*slot == 0) {
        *slot = block_alloc();
        memset(entries, 0, sizeof(entries));
        block_rw(*slot, entries, true);
    }
    block_rw(*slot, entries, false);
    if (alloc) {
        entries[off % (BLOCK_SIZE / 4)] = block_alloc();
        block_rw(*slot, entries, true);
    }
    return entries[off % (BLOCK_SIZE / 4)];
}

/* 对inode管理的数据做追加写 */
void inode_append(inode_disk_t *ip, void *data, unsigned int len)
{
    unsigned int old_blocks, new_blocks;
    unsigned int cut_len, tar_len; 
    unsigned int tmp, offset;
    char *data_new = (char*)data; 
    
    old_blocks = COUNT_BLOCKS(ip->size, BLOCK_SIZE);
    new_blocks = COUNT_BLOCKS(ip->size + len, BLOCK_SIZE);
    tmp = ip->size / BLOCK_SIZE;
    tar_len = len;

    /* 如果有必要, 扩充block空间 */
    if (new_blocks > old_blocks) {
        for(unsigned int i = old_blocks; i < new_blocks; i++)
            file_block(ip, i, true);
    }

    /* 分段写入各个block */
    while (len > 0)
    {
        if (tmp == ip->size / BLOCK_SIZE) { /* last old block */
            cut_len = MIN(BLOCK_SIZE - (ip->size % BLOCK_SIZE), len);
            offset = ip->size % BLOCK_SIZE;
            block_rw(file_block(ip, tmp, false), data_buf, false);
            memcpy(data_buf + offset, data_new, cut_len);
        } else { /* new block */
            cut_len = MIN(BLOCK_SIZE, len);
            memset(data_buf, 0, BLOCK_SIZE); /* 目录的空闲槽位必须是0, 不能留下缓冲区里的旧内容 */
            memcpy(data_buf, data_new, cut_len);
        }
        block_rw(file_block(ip, tmp, false), data_buf, true);

        len -= cut_len;
        data_new += cut_len;
        tmp++;
    }
    ip->size += tar_len;
}

/*
    /aaaa/bbb/ccc.elf -> ccc (取最后一级路径; 去掉".elf"扩展名, 其他扩展名保留)
    例如 stdio.h、libc.c、crt0.s 这些放进磁盘的文本文件保持原名 (Astra拓展: gcc用到)
    name的缓冲区至少MAXLEN_FILENAME字节
*/
static void get_name_from_path(char *path, char *name)
{
    char *basename = path;
    char *p = strrchr(path, '/');
    if (p != NULL)
        basename = p + 1;

    int len = (int)strlen(basename);
    if (len > 4 && strcmp(basename + len - 4, ".elf") == 0)
        len -= 4;
    if (len >= MAXLEN_FILENAME)
        len = MAXLEN_FILENAME - 1;
    memcpy(name, basename, len);
    name[len] = '\0';
}

/*
    磁盘上要创建的一个节点 (根目录、子目录或者文件)
*/
#define MAX_NODES 256
typedef struct node {
    inode_disk_t inode;
    unsigned int inode_num;
    char name[MAXLEN_FILENAME];
    int parent;           // 父目录在nodes[]中的下标 (根目录是它自己)
    int is_dir;
    const char *src;      // 文件内容来自宿主机上的这个文件 (目录为NULL)
} node_t;

static node_t nodes[MAX_NODES];
static int nnode;

static int add_node(const char *name, int parent, int is_dir, const char *src)
{
    if (nnode == MAX_NODES) {
        fprintf(stderr, "mkfs: too many files (at most %d)\n", MAX_NODES - 1);
        exit(1);
    }
    /* 同一目录下不能重名 */
    for (int i = 1; i < nnode; i++) {
        if (nodes[i].parent == parent && strcmp(nodes[i].name, name) == 0) {
            if (is_dir && nodes[i].is_dir)
                return i; /* 重复的-d: 沿用已有目录 */
            fprintf(stderr, "mkfs: duplicate name %s\n", name);
            exit(1);
        }
    }
    node_t *n = &nodes[nnode];
    memset(n, 0, sizeof(*n));
    strncpy(n->name, name, MAXLEN_FILENAME - 1);
    n->parent = parent;
    n->is_dir = is_dir;
    n->src = src;
    return nnode++;
}

/*
    按路径建立目录 (例如 test/pytest), 途中不存在的各级目录一并建立, 返回最后一级的下标
*/
static int add_dir(const char *path)
{
    char name[MAXLEN_FILENAME];
    int dir = 0;
    for (const char *p = path; ; ) {
        size_t len = strcspn(p, "/");
        if (len == 0 || len >= MAXLEN_FILENAME) {
            fprintf(stderr, "mkfs: -d: bad directory name '%s'\n", path);
            exit(1);
        }
        memcpy(name, p, len);
        name[len] = '\0';
        dir = add_node(name, dir, 1, NULL);
        if (p[len] == '\0')
            return dir;
        p += len + 1;
    }
}

/*
    用法: mkfs <disk.img> [文件 ...] [-d 目录 文件 ...] ...
    没有额外参数: 在根目录下放Lab7/Lab8测试用的ABCD.txt和abcd.txt
    有额外参数: 把这些文件(例如编译好的用户程序ELF)放入磁盘, 文件名取路径最后一级并去掉扩展名
               "-d 目录" 之后的文件放进这个目录 (从根目录算起, 可以有多级, 如test/pytest), 之前的文件放在根目录
    例如: mkfs disk.img -d bin sh.elf ls.elf -d test test_1.elf  得到 /bin/sh /bin/ls /test/test_1
*/
int main(int argc, char* argv[])
{
    assert(BLOCK_SIZE % sizeof(inode_disk_t) == 0);

    if (argc < 2) {
        fprintf(stderr, "usage: %s <disk.img> [file ...] [-d dir file ...] ...\n", argv[0]);
        exit(1);
    }

    /* step-0: 解析参数, 建立要创建的节点列表 (nodes[0]是根目录) */
    char name[MAXLEN_FILENAME];
    add_node("/", 0, 1, NULL);
    int cur_dir = 0;
    int nfile = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mkfs: -d needs a directory name\n");
                exit(1);
            }
            cur_dir = add_dir(argv[++i]);
            continue;
        }
        get_name_from_path(argv[i], name);
        add_node(name, cur_dir, 0, argv[i]);
        nfile++;
    }
    if (nfile == 0 && nnode == 1) { /* Lab7/Lab8的磁盘布局 */
        add_node("ABCD.txt", 0, 0, NULL);
        add_node("abcd.txt", 0, 0, NULL);
    }
    int lab9 = argc > 2; /* 有额外参数就是Lab9及之后的磁盘布局 */

	/* step-1: 填充 superblock 结构体 */
	sb.magic_num = FS_MAGIC;
	sb.block_size = BLOCK_SIZE;
	sb.inode_bitmap_firstblock = 1;
	sb.inode_bitmap_blocks = COUNT_BLOCKS(N_INODE, BIT_PER_BLOCK);
	sb.inode_firstblock = sb.inode_bitmap_firstblock + sb.inode_bitmap_blocks;
	sb.inode_blocks = COUNT_BLOCKS(N_INODE, INODE_PER_BLOCK);
	sb.data_bitmap_firstblock = sb.inode_firstblock + sb.inode_blocks;
	sb.data_bitmap_blocks = COUNT_BLOCKS(N_DATA_BLOCK, BIT_PER_BLOCK);
	sb.data_firstblock = sb.data_bitmap_firstblock + sb.data_bitmap_blocks;
	sb.data_blocks = N_DATA_BLOCK;
    sb.total_inodes = N_INODE;
	/* 日志区放在数据区之后 (Astra拓展九): 前面各区域的位置与没有日志时完全相同;
	   ftruncate得到的全0日志头表示"日志为空" */
	sb.log_firstblock = sb.data_firstblock + sb.data_blocks;
	sb.log_blocks = LOG_BLOCKS;
	sb.total_blocks = 1 + sb.inode_bitmap_blocks + sb.inode_blocks
			+ sb.data_bitmap_blocks + sb.data_blocks + sb.log_blocks;

    /* step-2: 创建磁盘文件 */
    disk_fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0666);
    if(disk_fd < 0) {
        perror(argv[1]);
        exit(1);
    }

    /* step-3: 把磁盘映像扩展到完整大小
       ftruncate得到的是稀疏文件: 没写过的部分读出来全是0, 既满足"清零的磁盘"又不会真的写入5GB数据 */
    printf("\nPreparing disk.img...\n\n");
    if (ftruncate(disk_fd, (off_t)BLOCK_SIZE * sb.total_blocks) < 0) {
        perror("ftruncate");
        exit(1);
    }

    /* step-4: 分配inode (根目录必须是第一个, 编号为ROOT_INODE_NUM) */
    for (int i = 0; i < nnode; i++) {
        nodes[i].inode_num = inode_alloc();
        inode_init(&nodes[i].inode, nodes[i].is_dir ? INODE_TYPE_DIR : INODE_TYPE_DATA,
                   INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
        /* 目录的链接数 = 父目录中的目录项 + 自己的"." (与内核mkdir的约定一致); Lab7/Lab8布局保持原来的1 */
        if (nodes[i].is_dir && lab9)
            nodes[i].inode.nlink = 2;
    }
    if (nodes[0].inode_num != ROOT_INODE_NUM) {
        printf("invalid root inode_num = %u\n", nodes[0].inode_num);
        return -1;
    }

    /* step-5: 填写每个目录的目录项: ".", "..", 然后是它的孩子 (超过一个块时inode_append会继续分配) */
    for (int d = 0; d < nnode; d++) {
        if (!nodes[d].is_dir)
            continue;
        static dentry_t dentry[MAX_NODES + 2];
        int n = 0;
        memset(dentry, 0, sizeof(dentry)); /* name没写满的部分也要是0, 否则会把栈上的垃圾数据写进磁盘 */
        dentry[n].inode_num = xint(nodes[d].inode_num);
        strcpy(dentry[n++].name, ".");
        dentry[n].inode_num = xint(nodes[nodes[d].parent].inode_num);
        strcpy(dentry[n++].name, "..");
        for (int i = 1; i < nnode; i++) {
            if (nodes[i].parent != d)
                continue;
            dentry[n].inode_num = xint(nodes[i].inode_num);
            strcpy(dentry[n++].name, nodes[i].name);
        }
        /* 先写"."和"..", 再写其他目录项 (分两次追加, 与原来的做法一致) */
        inode_append(&nodes[d].inode, dentry, sizeof(dentry_t) * 2);
        if (n > 2)
            inode_append(&nodes[d].inode, dentry + 2, sizeof(dentry_t) * (n - 2));
    }

    /* step-6: 填充文件内容 */
    char buf[BLOCK_SIZE];
    for (int i = 1; i < nnode; i++) {
        node_t *nd = &nodes[i];
        if (nd->is_dir)
            continue;
        if (nd->src == NULL) { /* Lab7/Lab8的两个测试文件 */
            char tmp[26];
            int upper = strcmp(nd->name, "ABCD.txt") == 0;
            for (int k = 0; k < 26; k++)
                tmp[k] = (upper ? 'A' : 'a') + k;
            for (int k = 0; k < (upper ? 200 : 500); k++)
                inode_append(&nd->inode, tmp, sizeof(tmp));
            continue;
        }
        int fd = open(nd->src, O_RDONLY);
        if (fd < 0) {
            perror(nd->src);
            exit(1);
        }
        while (1) {
            ssize_t read_len = read(fd, buf, BLOCK_SIZE);
            if (read_len < 0) {
                perror("read fail!");
                exit(1);
            }
            if (read_len == 0)
                break;
            inode_append(&nd->inode, buf, (unsigned int)read_len);
        }
        close(fd);
    }

    /* step-7: 写回super block和inode */
    sb.magic_num = xint(sb.magic_num);
    sb.block_size = xint(sb.block_size);
    sb.inode_bitmap_blocks = xint(sb.inode_bitmap_blocks);
    sb.inode_bitmap_firstblock = xint(sb.inode_bitmap_firstblock);
    sb.inode_blocks = xint(sb.inode_blocks);
    sb.inode_firstblock = xint(sb.inode_firstblock);
    sb.data_bitmap_blocks = xint(sb.data_bitmap_blocks);
    sb.data_bitmap_firstblock = xint(sb.data_bitmap_firstblock);
    sb.data_blocks = xint(sb.data_blocks);
    sb.data_firstblock = xint(sb.data_firstblock);
    sb.total_inodes = xint(sb.total_inodes);
    sb.total_blocks = xint(sb.total_blocks);
    sb.log_firstblock = xint(sb.log_firstblock);
    sb.log_blocks = xint(sb.log_blocks);
    memcpy(data_buf, &sb, sizeof(sb));
    block_rw(0, data_buf, true);

    for (int i = 0; i < nnode; i++) {
        inode_disk_t *ip = &nodes[i].inode;
        ip->type = xshort(ip->type);
        ip->major = xshort(ip->major);
        ip->minor = xshort(ip->minor);
        ip->nlink = xshort(ip->nlink);
        ip->size = xint(ip->size);
        for(int j = 0; j < INODE_INDEX_3; j++)
            ip->index[j] = xint(ip->index[j]);
        inode_rw(nodes[i].inode_num, ip, true);
    }

    /* step-8: 关闭磁盘文件 */
    close(disk_fd);

    return 0;
}