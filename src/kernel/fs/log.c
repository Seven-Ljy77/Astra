/*
 * 来源: 本项目原创，拓展九（文件系统日志）。GPL v2。
 * 参考: begin_op/end_op、log_write、提交与重放的基本做法沿用 MIT xv6 kernel/log.c 的设计（MIT License），代码自行编写；提交记录的校验和借鉴 Linux ext4/jbd2 的思想，算法为 FNV-1a。
 */
/*
    文件系统日志 (Astra 拓展九): 让一组磁盘修改"要么全部生效, 要么全部不生效"

    来源说明: 事务的基本做法 —— begin_op/end_op 界定一个系统调用的修改、log_write 代替直接写盘、
    提交时"先写日志、再写提交记录、再写回原位置、最后清空日志"、启动时重放 ——
    沿用 MIT xv6 (MIT License) 的 log.c 的设计思路; 下面这些是 Astra 自己的设计, 与 xv6 不同:
    1. 提交记录带校验和: Astra 的块是 4KB, 一次写入由 8 个扇区组成, 断电时可能只写进去一部分,
       不能像 xv6 那样假定"写头块是原子的"。重放前先核对校验和, 不对就丢弃整个事务。
    2. 位图块单独预留: 一个事务里不论释放多少块, 改到的位图块最多就是全部位图块 (本磁盘 42 个),
       同一个位图块在事务里只占一个位置。所以把位图块从"每个操作最多写几块"的估算里拿出来,
       在日志里给它们固定预留位置; 删除一个很大的文件也不会撑爆日志。
    3. 延迟提交 (写回): 操作结束时不一定马上提交, 而是让后续操作继续往同一个事务里写;
       同一个块被反复修改 (位图、inode、目录块) 只在提交时写一次。
       满足以下任一条件才提交: 日志快满了、事务存在超过 COMMIT_TICKS、有人调用 sync。
       系统空闲时由 1 号进程每 0.5 秒调用一次 sync, 相当于传统 Unix 的 update 守护进程,
       所以最多丢失约 1 秒内的修改, 但不会出现"一半生效"的状态。
    4. 可重入的 begin_op: 进程记录自己的嵌套深度, 系统调用外层已经在事务中时, 内层直接返回。

    磁盘上的日志区 (mkfs 放在数据区之后):
        log_firstblock      日志头 (log_header_t): 魔数、块数 n、事务序号、校验和、n 个原位置块号
        log_firstblock+1~   n 个块的新内容
*/
#include "mod.h"
#include "../trap/mod.h"

extern super_block_t sb;

#ifdef FS_LOG

static struct {
    spinlock_t lk;
    bool enabled;
    uint32 start;          // 日志头所在的块
    uint32 nslots;         // 可以存放数据的块数 (日志区大小 - 1)
    uint32 meta_cap;       // 给非位图块的位置数 = nslots - 全部位图块
    int outstanding;       // 正在进行中的操作数
    bool committing;       // 正在提交
    bool waiting;          // 有操作在等待日志空间
    bool sync_req;         // 有人要求尽快提交
    uint32 n;              // 当前事务中的块数
    uint32 nmeta;          // 其中非位图块的个数
    uint32 block[LOG_BLOCKS];
    uint64 seq;            // 最近一次提交的事务序号
    uint64 tx_start;       // 当前事务第一次写入的时刻 (滴答)
    uint8 *hdr;            // 写日志头用的页面
    fsstat_t stat;
} log;

static void log_commit_locked(void);

static bool is_bitmap_block(uint32 b)
{
    return (b >= sb.inode_bitmap_firstblock && b < sb.inode_bitmap_firstblock + sb.inode_bitmap_blocks) ||
           (b >= sb.data_bitmap_firstblock && b < sb.data_bitmap_firstblock + sb.data_bitmap_blocks);
}

/* 启动时: 如果日志里有一个完整提交的事务, 把它写回原位置 */
static void recover(void)
{
    buffer_t *hb = buffer_get(log.start);
    log_header_t *lh = (log_header_t *)hb->data;

    if (lh->magic != LOG_MAGIC || lh->n == 0) {
        log.seq = lh->magic == LOG_MAGIC ? lh->seq : 0;
        buffer_put(hb);
        printf("log: clean (%d blocks at block %d)\n", (int)(log.nslots + 1), (int)log.start);
        return;
    }

    uint32 n = lh->n;
    bool ok = n <= log.nslots;
    for (uint32 i = 0; ok && i < n; i++)
        ok = lh->block[i] < log.start; /* 只能写回文件系统区域 */

    /* 第一遍: 核对校验和 (日志中的块逐个读入, 读完就放回缓存) */
    uint32 sum = ok ? log_checksum_begin(lh) : 0;
    for (uint32 i = 0; ok && i < n; i++) {
        buffer_t *lb = buffer_get(log.start + 1 + i);
        sum = log_checksum_add(sum, lb->data);
        buffer_put(lb);
    }
    ok = ok && sum == lh->checksum;

    log.seq = lh->seq;
    if (!ok) {
        printf("log: discarded incomplete transaction %d (%d blocks)\n", (int)lh->seq, (int)n);
    } else {
        /* 第二遍: 写回原位置 */
        for (uint32 i = 0; i < n; i++) {
            buffer_t *lb = buffer_get(log.start + 1 + i);
            buffer_t *db = buffer_get(lh->block[i]);
            memmove(db->data, lb->data, BLOCK_SIZE);
            buffer_write(db);
            buffer_put(db);
            buffer_put(lb);
        }
        log.stat.replayed = n;
        printf("log: replayed transaction %d (%d blocks)\n", (int)lh->seq, (int)n);
    }

    /* 清空日志头: 重放是幂等的, 在这之前再次断电也没关系 */
    lh->n = 0;
    buffer_write(hb);
    buffer_put(hb);
}

void log_init(void)
{
    spinlock_init(&log.lk, "log");
    if (sb.log_blocks < 2) {
        printf("log: disabled (no log area on this disk)\n");
        return;
    }
    log.start = sb.log_firstblock;
    log.nslots = MIN(sb.log_blocks, (uint32)LOG_BLOCKS) - 1;
    uint32 bitmaps = sb.inode_bitmap_blocks + sb.data_bitmap_blocks;
    assert(log.nslots >= bitmaps + MAXOPBLOCKS, "log_init: log area too small");
    log.meta_cap = log.nslots - bitmaps;
    log.hdr = pmem_alloc(true);
    recover();
    log.enabled = true;
}

/* 一个操作(通常是一个系统调用)开始: 等到日志里有足够的空间 */
void begin_op(void)
{
    proc_t *p = myproc();
    if (!log.enabled || p->fs_op_depth++ > 0)
        return;

    spinlock_acquire(&log.lk);
    while (1) {
        if (log.committing) {
            proc_sleep(&log, &log.lk);
        } else if (log.nmeta + (uint32)(log.outstanding + 1) * MAXOPBLOCKS > log.meta_cap) {
            /* 空间不够: 没有别的操作在进行就自己提交, 否则等最后一个操作结束时提交 */
            if (log.outstanding == 0) {
                log_commit_locked();
            } else {
                log.waiting = true;
                proc_sleep(&log, &log.lk);
            }
        } else {
            log.outstanding++;
            break;
        }
    }
    spinlock_release(&log.lk);
}

/* 一个操作结束: 如果它是最后一个进行中的操作, 并且满足提交条件, 就由它来提交 */
void end_op(void)
{
    proc_t *p = myproc();
    if (!log.enabled)
        return;
    assert(p->fs_op_depth > 0, "end_op: not in an operation");
    if (--p->fs_op_depth > 0)
        return;

    spinlock_acquire(&log.lk);
    log.outstanding--;
    if (log.outstanding == 0) {
        bool old = timer_get_ticks() - log.tx_start >= COMMIT_TICKS;
        bool full = log.nmeta + MAXOPBLOCKS > log.meta_cap;
        if (log.n > 0 && (log.sync_req || log.waiting || old || full))
            log_commit_locked();
        log.sync_req = false;
    }
    /* 释放了预留的空间, 等待空间的操作可以再试一次 */
    proc_wakeup(&log);
    spinlock_release(&log.lk);
}

/* 代替 buffer_write: 只把块登记到当前事务, 并把它钉在缓存里, 直到提交后写回 */
void log_write(buffer_t *b)
{
    if (!log.enabled) {
        buffer_write(b);
        return;
    }
    assert(myproc()->fs_op_depth > 0, "log_write: outside of an operation");

    spinlock_acquire(&log.lk);
    log.stat.log_writes++;
    uint32 i;
    for (i = 0; i < log.n; i++)
        if (log.block[i] == b->block_num)
            break;
    if (i < log.n) {
        log.stat.absorbed++; /* 这个块已经在事务里了: 提交时只写一次 */
    } else {
        bool bm = is_bitmap_block(b->block_num);
        assert(log.n < log.nslots && (bm || log.nmeta < log.meta_cap), "log_write: transaction too big");
        if (log.n == 0)
            log.tx_start = timer_get_ticks();
        log.block[log.n++] = b->block_num;
        if (!bm)
            log.nmeta++;
        buffer_pin(b);
    }
    spinlock_release(&log.lk);
}

/* 把日志头写到磁盘 (n == 0 表示日志为空) */
static void write_header(uint32 n, uint32 checksum)
{
    log_header_t *lh = (log_header_t *)log.hdr;
    memset(log.hdr, 0, BLOCK_SIZE);
    lh->magic = LOG_MAGIC;
    lh->n = n;
    lh->seq = log.seq;
    for (uint32 i = 0; i < n; i++)
        lh->block[i] = log.block[i];
    lh->checksum = n > 0 ? checksum : 0;
    buffer_write_page(log.hdr, log.start);
}

/*
    提交 (调用者持有 log.lk, 并保证 outstanding == 0):
    提交期间放开 log.lk 去读写磁盘, 用 committing 挡住新的操作
*/
static void log_commit_locked(void)
{
    log.committing = true;
    spinlock_release(&log.lk);

    uint32 n = log.n;
    log.seq++;

    /* 1. 把每个块的新内容写进日志区, 同时计算校验和 */
    log_header_t *lh = (log_header_t *)log.hdr;
    lh->seq = log.seq;
    lh->n = n;
    for (uint32 i = 0; i < n; i++)
        lh->block[i] = log.block[i];
    uint32 sum = log_checksum_begin(lh);
    for (uint32 i = 0; i < n; i++) {
        buffer_t *b = buffer_get(log.block[i]);
        sum = log_checksum_add(sum, b->data);
        buffer_write_page(b->data, log.start + 1 + i);
        buffer_put(b);
    }

    /* 2. 写提交记录: 这一步完成之后, 事务就算提交了 */
    write_header(n, sum);

    /* 3. 写回原位置, 解除钉住 */
    for (uint32 i = 0; i < n; i++) {
        buffer_t *b = buffer_get(log.block[i]);
        buffer_write(b);
        buffer_unpin(b);
        buffer_put(b);
    }

    /* 4. 清空日志 */
    write_header(0, 0);

    log.stat.commits++;
    log.stat.committed_blocks += n;

    spinlock_acquire(&log.lk);
    log.n = 0;
    log.nmeta = 0;
    log.waiting = false;
    log.committing = false;
    proc_wakeup(&log);
}

/* sync: 让当前事务立即提交, 等它写完再返回 */
void log_sync(void)
{
    if (!log.enabled)
        return;
    begin_op();
    spinlock_acquire(&log.lk);
    log.sync_req = true;
    uint64 target = log.seq + 1;
    bool pending = log.n > 0;
    spinlock_release(&log.lk);
    end_op();

    /* 别的操作还没结束时由它们中的最后一个提交, 在这里等提交完成 */
    spinlock_acquire(&log.lk);
    while (pending && (log.seq < target || log.committing))
        proc_sleep(&log, &log.lk);
    spinlock_release(&log.lk);
}

void log_get_stat(fsstat_t *st)
{
    spinlock_acquire(&log.lk);
    *st = log.stat;
    st->log_enabled = log.enabled;
    st->log_size = log.enabled ? log.nslots + 1 : 0;
    st->pending = log.n;
    spinlock_release(&log.lk);
    virtio_get_stat(&st->disk_reads, &st->disk_writes);
}

#else /* 不使用日志 (FSLOG=0, 或者 lab7/lab8 的测试): 每次修改都直接写盘, 与基础版本相同 */

void log_init(void) { printf("log: disabled (FSLOG=0)\n"); }
void begin_op(void) {}
void end_op(void) {}
void log_write(buffer_t *b) { buffer_write(b); }
void log_sync(void) {}
void log_get_stat(fsstat_t *st)
{
    memset(st, 0, sizeof(*st));
    virtio_get_stat(&st->disk_reads, &st->disk_writes);
}

#endif
