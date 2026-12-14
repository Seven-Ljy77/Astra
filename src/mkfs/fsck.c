/*
 * 来源: 本项目原创，拓展九（文件系统日志）。GPL v2。
 */
/*
    fsck: 在宿主机上检查 Astra 磁盘映像的一致性 (Astra 拓展九)

    用法: fsck disk.img [-v]
    退出码: 0 = 一致; 1 = 发现问题; 2 = 无法读取映像

    检查内容:
    1. 日志: 有一个已提交(校验和正确)的事务时, 先把它"虚拟地"重放(只在内存里覆盖对应的块),
       在重放后的视图上做检查 —— 这就是内核下次启动时看到的文件系统;
       校验和不对说明提交记录没写完, 内核会丢弃它, fsck 也忽略它
    2. 从根目录出发遍历整棵目录树:
       - 每个可达的 inode 在 inode 位图中已分配, 类型合法, 目录的 "." 和 ".." 正确
       - 每个可达 inode 引用的块(数据块和索引块)都在数据区内、在数据位图中已分配、只被引用一次
       - 普通文件的块数与 size 一致 (Astra 的文件没有空洞)
       - 链接数: 普通文件 = 指向它的目录项数; 目录 = 父目录中的目录项 + 自己的 "." (根目录固定为 2)
    3. 反过来: 位图中已分配、却不可达的 inode 和数据块都是泄漏

    数据结构定义来自 mkfs.h (与内核 src/kernel/fs/type.h 保持一致); 假设宿主机是小端序 (与 RISC-V 相同)
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdarg.h>
#include "mkfs.h"

static int disk_fd;
static super_block_t sb;
static int verbose;
static int problems;

/* 已提交事务的重放视图: home 块号 -> 日志中的副本 */
static unsigned int replay_n;
static unsigned int replay_home[LOG_BLOCKS];
static unsigned char *replay_data[LOG_BLOCKS];

static void problem(const char *fmt, ...)
{
    problems++;
    if (problems <= 50) {
        va_list ap;
        va_start(ap, fmt);
        printf("  problem: ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    } else if (problems == 51) {
        printf("  ... (more problems not shown)\n");
    }
}

static void read_raw(unsigned int block_num, void *buf)
{
    if (pread(disk_fd, buf, BLOCK_SIZE, (off_t)block_num * BLOCK_SIZE) != BLOCK_SIZE) {
        fprintf(stderr, "fsck: cannot read block %u\n", block_num);
        exit(2);
    }
}

/* 读一个块: 如果已提交的事务里有它的新版本, 读到的是新版本 */
static void read_block(unsigned int block_num, void *buf)
{
    for (unsigned int i = replay_n; i > 0; i--) {
        if (replay_home[i - 1] == block_num) {
            memcpy(buf, replay_data[i - 1], BLOCK_SIZE);
            return;
        }
    }
    read_raw(block_num, buf);
}

/* 检查日志区, 有已提交的事务就建立重放视图 */
static void check_log(void)
{
    if (sb.log_blocks == 0) {
        printf("log: none (file system without a log)\n");
        return;
    }
    static unsigned char hbuf[BLOCK_SIZE];
    read_raw(sb.log_firstblock, hbuf);
    log_header_t *lh = (log_header_t *)hbuf;

    if (lh->magic != LOG_MAGIC || lh->n == 0) {
        printf("log: empty\n");
        return;
    }
    if (lh->n > sb.log_blocks - 1) {
        printf("log: header claims %u blocks (more than the log holds), ignored like the kernel does\n", lh->n);
        return;
    }

    unsigned int sum = log_checksum_begin(lh);
    for (unsigned int i = 0; i < lh->n; i++) {
        replay_data[i] = malloc(BLOCK_SIZE);
        read_raw(sb.log_firstblock + 1 + i, replay_data[i]);
        sum = log_checksum_add(sum, replay_data[i]);
    }
    if (sum != lh->checksum) {
        printf("log: transaction %llu (%u blocks) has a bad checksum: incomplete commit, ignored like the kernel does\n",
               (unsigned long long)lh->seq, lh->n);
        for (unsigned int i = 0; i < lh->n; i++)
            free(replay_data[i]);
        return;
    }
    /* 建立重放视图; 越界的块(内核同样会拒绝重放)只报告, 不放进视图 */
    for (unsigned int i = 0; i < lh->n; i++) {
        if (lh->block[i] >= sb.log_firstblock) {
            problem("log: committed transaction writes block %u, outside the file system area", lh->block[i]);
            free(replay_data[i]);
            continue;
        }
        replay_home[replay_n] = lh->block[i];
        replay_data[replay_n++] = replay_data[i];
    }
    printf("log: committed transaction %llu with %u blocks; checking the state after replay "
           "(the kernel replays it at the next boot)\n", (unsigned long long)lh->seq, lh->n);
}

/* ---------------- 位图 ---------------- */

static unsigned char *inode_bitmap, *data_bitmap;
static unsigned char *inode_seen;     /* 遍历中访问过的 inode */
static unsigned char *block_seen;     /* 被可达 inode 引用的数据块 (下标: 相对数据区起点) */
static unsigned short *link_count;    /* 指向每个 inode 的目录项数 (不含 "..") */

static unsigned char *load_bitmap(unsigned int first, unsigned int nblocks)
{
    unsigned char *bm = malloc((size_t)nblocks * BLOCK_SIZE);
    for (unsigned int i = 0; i < nblocks; i++)
        read_block(first + i, bm + (size_t)i * BLOCK_SIZE);
    return bm;
}

static int bit(unsigned char *bm, unsigned int i)
{
    return (bm[i / 8] >> (i % 8)) & 1;
}

/* ---------------- inode ---------------- */

static void read_inode(unsigned int inum, inode_disk_t *out)
{
    static unsigned char buf[BLOCK_SIZE];
    read_block(sb.inode_firstblock + inum / INODE_PER_BLOCK, buf);
    *out = ((inode_disk_t *)buf)[inum % INODE_PER_BLOCK];
}

/* 登记 inode 引用的一个块; 返回它是否可用 (在数据区内) */
static int use_block(unsigned int inum, unsigned int block_num)
{
    if (block_num < sb.data_firstblock || block_num >= sb.data_firstblock + sb.data_blocks) {
        problem("inode %u refers to block %u outside the data area", inum, block_num);
        return 0;
    }
    unsigned int d = block_num - sb.data_firstblock;
    if (block_seen[d])
        problem("block %u is referenced more than once (again by inode %u)", block_num, inum);
    block_seen[d] = 1;
    if (!bit(data_bitmap, d))
        problem("block %u is used by inode %u but free in the data bitmap", block_num, inum);
    return 1;
}

/* 目录的数据块按逻辑顺序记下来, 供之后读目录项 (dir_blocks为NULL时不记录) */
static unsigned int *dir_blocks;
static unsigned int dir_nblocks;

/* 递归登记索引块下的所有块, 返回其中数据块的个数; level 0 表示 block_num 本身是数据块 */
static unsigned int walk_index(unsigned int inum, unsigned int block_num, int level)
{
    if (!use_block(inum, block_num))
        return 0;
    if (level == 0) {
        if (dir_blocks != NULL)
            dir_blocks[dir_nblocks++] = block_num;
        return 1;
    }
    unsigned int *entries = malloc(BLOCK_SIZE);
    read_block(block_num, entries);
    unsigned int count = 0;
    for (unsigned int i = 0; i < BLOCK_SIZE / sizeof(unsigned int); i++) {
        if (entries[i] == 0)
            break; /* Astra 的文件没有空洞: 遇到空格子就是末尾 */
        count += walk_index(inum, entries[i], level - 1);
    }
    free(entries);
    return count;
}

static unsigned int walk_blocks(unsigned int inum, inode_disk_t *ip)
{
    unsigned int count = 0;
    for (int i = 0; i < INODE_INDEX_3; i++) {
        if (ip->index[i] == 0)
            break;
        int level = i < INODE_INDEX_1 ? 0 : (i < INODE_INDEX_2 ? 1 : 2);
        count += walk_index(inum, ip->index[i], level);
    }
    return count;
}

/* ---------------- 目录树遍历 ---------------- */

static unsigned int *queue, qhead, qtail;
static unsigned int *parent_of;

static void visit(unsigned int inum, unsigned int parent)
{
    inode_disk_t di;
    read_inode(inum, &di);
    inode_seen[inum] = 1;
    parent_of[inum] = parent;

    if (!bit(inode_bitmap, inum))
        problem("inode %u is reachable but free in the inode bitmap", inum);

    if (di.type == INODE_TYPE_DIVICE)
        return;
    if (di.type != INODE_TYPE_DATA && di.type != INODE_TYPE_DIR) {
        problem("inode %u has an invalid type %u", inum, (unsigned short)di.type);
        return;
    }

    dir_nblocks = 0;
    if (di.type == INODE_TYPE_DIR)
        dir_blocks = malloc((size_t)sb.data_blocks * sizeof(unsigned int));
    unsigned int nblocks = walk_blocks(inum, &di);
    unsigned int *blocks = dir_blocks;
    dir_blocks = NULL;
    if (di.type == INODE_TYPE_DATA) {
        unsigned int expect = COUNT_BLOCKS(di.size, BLOCK_SIZE);
        if (nblocks != expect)
            problem("file inode %u has %u data blocks but its size %u needs %u", inum, nblocks, di.size, expect);
        return;
    }

    /* 目录: 数据块数与size一致 (size是用到过的范围, 是目录项大小的整数倍) */
    unsigned int expect = COUNT_BLOCKS(di.size, BLOCK_SIZE);
    if (nblocks != expect || di.size % sizeof(dentry_t) != 0)
        problem("directory inode %u has %u data blocks and size %u", inum, nblocks, di.size);
    if (nblocks == 0) {
        free(blocks);
        return;
    }
    dentry_t *de = malloc(BLOCK_SIZE);
    int has_dot = 0, has_dotdot = 0;
    for (unsigned int n = 0; n < nblocks * DENTRY_PER_BLOCK; n++) {
        unsigned int i = n % DENTRY_PER_BLOCK;
        if (i == 0)
            read_block(blocks[n / DENTRY_PER_BLOCK], de);
        if (de[i].name[0] == 0)
            continue;
        if (n >= di.size / sizeof(dentry_t))
            problem("directory inode %u has an entry beyond its size", inum);
        unsigned int child = de[i].inode_num;
        if (child >= sb.total_inodes) {
            problem("directory inode %u has an entry pointing to invalid inode %u", inum, child);
            continue;
        }
        if (strcmp(de[i].name, ".") == 0) {
            has_dot = 1;
            if (child != inum)
                problem("directory inode %u: \".\" points to %u", inum, child);
            link_count[child]++;
            continue;
        }
        if (strcmp(de[i].name, "..") == 0) {
            has_dotdot = 1;
            if (child != parent)
                problem("directory inode %u: \"..\" points to %u", inum, child);
            continue;
        }
        link_count[child]++;
        if (verbose)
            printf("    %u/%s -> %u\n", inum, de[i].name, child);
        if (!inode_seen[child]) {
            inode_seen[child] = 1;
            parent_of[child] = inum;
            queue[qtail++] = child;
        }
    }
    free(de);
    free(blocks);
    if (!has_dot || !has_dotdot)
        problem("directory inode %u is missing \".\" or \"..\"", inum);
}

int main(int argc, char *argv[])
{
    if (argc < 2) {
        fprintf(stderr, "usage: fsck disk.img [-v]\n");
        return 2;
    }
    verbose = argc > 2 && strcmp(argv[2], "-v") == 0;
    disk_fd = open(argv[1], O_RDONLY);
    if (disk_fd < 0) {
        perror(argv[1]);
        return 2;
    }

    static unsigned char buf[BLOCK_SIZE];
    read_raw(FS_SB_BLOCK, buf);
    memcpy(&sb, buf, sizeof(sb));
    if (sb.magic_num != FS_MAGIC) {
        fprintf(stderr, "fsck: bad super block magic\n");
        return 2;
    }

    check_log();

    inode_bitmap = load_bitmap(sb.inode_bitmap_firstblock, sb.inode_bitmap_blocks);
    data_bitmap = load_bitmap(sb.data_bitmap_firstblock, sb.data_bitmap_blocks);
    inode_seen = calloc(sb.total_inodes, 1);
    block_seen = calloc(sb.data_blocks, 1);
    link_count = calloc(sb.total_inodes, sizeof(unsigned short));
    parent_of = calloc(sb.total_inodes, sizeof(unsigned int));
    queue = calloc(sb.total_inodes, sizeof(unsigned int));

    /* 广度优先遍历目录树 (每个 inode 只入队一次, 所以硬链接不会被重复检查) */
    inode_seen[ROOT_INODE_NUM] = 1;
    visit(ROOT_INODE_NUM, ROOT_INODE_NUM);
    while (qhead < qtail) {
        unsigned int inum = queue[qhead++];
        visit(inum, parent_of[inum]);
    }

    /* 链接数 */
    unsigned int ninodes = 0;
    for (unsigned int i = 0; i < sb.total_inodes; i++) {
        if (!inode_seen[i])
            continue;
        ninodes++;
        inode_disk_t di;
        read_inode(i, &di);
        unsigned int expect = link_count[i] + (i == ROOT_INODE_NUM ? 1 : 0);
        if ((unsigned int)di.nlink != expect)
            problem("inode %u has nlink %u but %u directory entries refer to it", i, (unsigned short)di.nlink, expect);
    }

    /* 泄漏: 位图里已分配但不可达 */
    unsigned int leaked_inodes = 0, leaked_blocks = 0, used_blocks = 0;
    for (unsigned int i = 0; i < sb.total_inodes; i++)
        if (bit(inode_bitmap, i) && !inode_seen[i]) {
            leaked_inodes++;
            problem("inode %u is allocated in the bitmap but not reachable (leaked)", i);
        }
    for (unsigned int d = 0; d < sb.data_blocks; d++) {
        if (block_seen[d])
            used_blocks++;
        if (bit(data_bitmap, d) && !block_seen[d]) {
            leaked_blocks++;
            problem("block %u is allocated in the bitmap but not referenced (leaked)", sb.data_firstblock + d);
        }
    }

    printf("fsck: %u inodes, %u blocks in use, %u leaked inodes, %u leaked blocks, %d problems: %s\n",
           ninodes, used_blocks, leaked_inodes, leaked_blocks, problems, problems == 0 ? "CLEAN" : "INCONSISTENT");
    return problems == 0 ? 0 : 1;
}
