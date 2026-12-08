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
        if (new_blocks > INODE_BLOCK_INDEX_1) { // 出于简化考虑, 暂不启用间接映射
            printf("inode_append: data len out of space!\n");
            return;
        }
        for(int i = old_blocks; i < new_blocks; i++)
            ip->index[i] = block_alloc();
    }

    /* 分段写入各个block */
    while (len > 0)
    {
        if (tmp == ip->size / BLOCK_SIZE) { /* last old block */
            cut_len = MIN(BLOCK_SIZE - (ip->size % BLOCK_SIZE), len);
            offset = ip->size % BLOCK_SIZE;
            block_rw(ip->index[tmp], data_buf, false);
            memcpy(data_buf + offset, data_new, cut_len);
        } else { /* new block */
            cut_len = MIN(BLOCK_SIZE, len);
            memcpy(data_buf, data_new, cut_len);
        }
        block_rw(ip->index[tmp], data_buf, true);

        len -= cut_len;
        data_new += cut_len;
        tmp++;
    }
    ip->size += tar_len;
}

/*
    /aaaa/bbb/ccc.elf -> ccc (取最后一级路径, 并去掉第一个'.'之后的扩展名)
    name的缓冲区至少MAXLEN_FILENAME字节
*/
static void get_name_from_path(char *path, char *name)
{
    char *basename = path;
    char *p = strrchr(path, '/');
    if (p != NULL)
        basename = p + 1;

    char *dot = strchr(basename, '.');
    int len = dot != NULL ? (int)(dot - basename) : (int)strlen(basename);
    if (len >= MAXLEN_FILENAME)
        len = MAXLEN_FILENAME - 1;
    memcpy(name, basename, len);
    name[len] = '\0';
}

/*
    用法: mkfs <disk.img> [文件1 文件2 ...]
    没有额外参数: 在根目录下放Lab7/Lab8测试用的ABCD.txt和abcd.txt
    有额外参数: 把这些文件(例如编译好的测试程序ELF)放入根目录, 文件名取路径最后一级并去掉扩展名
*/
int main(int argc, char* argv[])
{
    assert(BLOCK_SIZE % sizeof(inode_disk_t) == 0);

    if (argc < 2 || argc - 2 > ELF_MAXARGS - 2) {
        fprintf(stderr, "usage: %s <disk.img> [file ...] (at most %d files)\n", argv[0], ELF_MAXARGS - 2);
        exit(1);
    }

    inode_disk_t inode[ELF_MAXARGS];
    unsigned int inode_num[ELF_MAXARGS];
    dentry_t dentry[ELF_MAXARGS];
    int nfile = argc - 2;
    int ninode = 1 + (nfile > 0 ? nfile : 2); /* 根目录 + 其他文件 */

    /* 目录项的name没写满的部分也要是0, 否则会把栈上的垃圾数据写进磁盘 */
    memset(dentry, 0, sizeof(dentry));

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
	sb.total_blocks = 1 + sb.inode_bitmap_blocks + sb.inode_blocks
			+ sb.data_bitmap_blocks + sb.data_blocks;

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

    /* step-4: 制作根目录 */
    inode_num[0] = inode_alloc();
    if (inode_num[0] != ROOT_INODE_NUM) {
        printf("invalid inode[i]_num = %u\n", inode_num[0]);
        return -1;
    }
    inode_init(&inode[0], INODE_TYPE_DIR, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);

    dentry[0].inode_num = xint(inode_num[0]);
    dentry[1].inode_num = xint(inode_num[0]);
    strcpy(dentry[0].name, ".");
    strcpy(dentry[1].name, "..");
    inode_append(&inode[0], dentry, sizeof(dentry_t) * 2);
    if (nfile > 0)
        inode[0].nlink = 2; /* Lab9: 目录的链接数 = 父目录中的目录项 + 自己的"." (根目录的父目录是它自己) */

    /* step-5: 在根目录下创建文件 */
    char name[MAXLEN_FILENAME];
    for (int i = 1; i < ninode; i++) {
        inode_num[i] = inode_alloc();
        inode_init(&inode[i], INODE_TYPE_DATA, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
        dentry[i + 1].inode_num = xint(inode_num[i]);
        if (nfile == 0) {
            strcpy(dentry[i + 1].name, i == 1 ? "ABCD.txt" : "abcd.txt");
        } else {
            get_name_from_path(argv[i + 1], name);
            strcpy(dentry[i + 1].name, name);
        }
    }
    inode_append(&inode[0], dentry + 2, sizeof(dentry_t) * (ninode - 1));

    /* step-6: 填充文件内容 */
    if (nfile == 0) {
        char tmp[26];
        for (int i = 0; i < 26; i++)
            tmp[i] = 'A' + i;
        for (int i = 0; i < 200; i++)
            inode_append(&inode[1], tmp, sizeof(tmp));
        for (int i = 0; i < 26; i++)
            tmp[i] = 'a' + i;
        for (int i = 0; i < 500; i++)
            inode_append(&inode[2], tmp, sizeof(tmp));
    } else {
        char buf[BLOCK_SIZE];
        for (int i = 1; i < ninode; i++) {
            int fd = open(argv[i + 1], O_RDONLY);
            if (fd < 0) {
                perror(argv[i + 1]);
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
                inode_append(&inode[i], buf, (unsigned int)read_len);
            }
            close(fd);
        }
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
    memcpy(data_buf, &sb, sizeof(sb));
    block_rw(0, data_buf, true);

    for (int i = 0; i < ninode; i++) {
        inode[i].type = xshort(inode[i].type);
        inode[i].major = xshort(inode[i].major);
        inode[i].minor = xshort(inode[i].minor);
        inode[i].nlink = xshort(inode[i].nlink);
        inode[i].size = xint(inode[i].size);
        for(int j = 0; j < INODE_INDEX_3; j++)
            inode[i].index[j] = xint(inode[i].index[j]);
        inode_rw(inode_num[i], &inode[i], true);
    }

    /* step-8: 关闭磁盘文件 */
    close(disk_fd);

    return 0;
}