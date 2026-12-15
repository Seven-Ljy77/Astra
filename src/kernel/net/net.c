/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
/*
    协议栈(Rust, src/kernel/rust/src/net)与内核其他部分的连接: 锁、睡眠唤醒、用户内存的拷贝、打开文件

    一把锁net_lk保护网卡和整个协议栈。收包在网卡中断里直接处理完, 协议栈内部不睡眠,
    持有锁的时间与处理的报文数成正比 (一次中断最多十几个)。
    加锁顺序: net_lk -> 进程锁 (唤醒), net_lk -> 时钟锁。
    用户内存的拷贝放在锁外面, 经过一页内核缓冲区: 缺页处理可能申请内存, 不应当挡住收包。

    RUST=0时没有协议栈: 创建套接字返回失败, 其他函数什么也不做。
*/
#include "mod.h"
#include "../fs/mod.h"
#include "../lib/mod.h"
#include "../mem/mod.h"
#include "../proc/mod.h"
#include "../trap/mod.h"

#ifdef ASTRA_RUST

static spinlock_t net_lk;
static struct {
    int timed_waiters; // 带超时的等待者人数; 大于0时每个时钟滴答唤醒它们检查时间
} chan[NET_NSOCK];     // 每个套接字的等待位置

void net_init(void)
{
    spinlock_init(&net_lk, "net");
#ifndef LAB_SELFTEST
    const uint8 *mac = virtio_net_init();
    spinlock_acquire(&net_lk);
    rs_net_init(mac);
    virtio_net_start();
    spinlock_release(&net_lk);
    printf(mac ? "net: virtio-net at 10.0.2.15\n" : "net: no network card, loopback only\n");
#endif
}

void net_intr(void)
{
    spinlock_acquire(&net_lk);
    virtio_net_poll();
    spinlock_release(&net_lk);
}

void net_timer_tick(void)
{
#ifndef LAB_SELFTEST
    spinlock_acquire(&net_lk);
    rs_net_tick();
    for (int i = 0; i < NET_NSOCK; i++)
        if (chan[i].timed_waiters > 0)
            proc_wakeup(&chan[i]);
    spinlock_release(&net_lk);
#endif
}

void net_wake(int sock)
{
    proc_wakeup(&chan[sock]);
}

/* 新建套接字, 以打开文件的形式返回 */
int net_open(uint32 type, file_t **pfile)
{
    file_t *file = file_alloc();
    if (file == NULL)
        return NET_EINVAL;
    spinlock_acquire(&net_lk);
    int sock = rs_net_open(type);
    spinlock_release(&net_lk);
    if (sock < 0) {
        file_free_unused(file);
        return sock;
    }
    file->type = FILE_TYPE_SOCK;
    file->sock = sock;
    *pfile = file;
    return 0;
}

/* 最后一个引用消失时由file_close调用 (等待中的系统调用持有引用, 所以这时没有人在等) */
void net_close(int sock)
{
    spinlock_acquire(&net_lk);
    rs_net_close(sock);
    spinlock_release(&net_lk);
}

/* 绑定本地端口, 返回端口号 */
int64 net_bind(int sock, uint16 port)
{
    spinlock_acquire(&net_lk);
    int64 ret = rs_net_bind(sock, port);
    spinlock_release(&net_lk);
    return ret;
}

int64 net_sendto(int sock, uint32 len, uint64 src, netaddr_t *to)
{
    if (len > NET_MSG_MAX)
        return NET_EMSGSIZE;
    uint8 *page = pmem_alloc_reserve(true, 64);
    if (page == NULL)
        return NET_EINVAL;
    int64 ret = NET_EINVAL;
    if (uvm_copyin(myproc()->mm->pgtbl, (uint64)page, src, len) == 0) {
        spinlock_acquire(&net_lk);
        ret = rs_net_sendto(sock, page, len, to);
        spinlock_release(&net_lk);
    }
    pmem_free((uint64)page, true);
    return ret;
}

/* 接收一个报文; timeout是最多等待的滴答数, 0表示一直等 */
int64 net_recvfrom(int sock, uint32 len, uint64 dst, netaddr_t *from, uint64 timeout)
{
    uint8 *page = pmem_alloc_reserve(true, 64);
    if (page == NULL)
        return NET_EINVAL;
    int64 ret;

    spinlock_acquire(&net_lk);
    uint64 deadline = timer_get_ticks() + timeout;
    while ((ret = rs_net_recvfrom(sock, page, MIN(len, (uint32)NET_MSG_MAX), from)) == NET_EAGAIN) {
        if (proc_signal_pending(myproc())) {
            if (timeout == 0)
                proc_mark_interrupted(); // 被停止、继续之后重新等待
            ret = NET_EINTR;
            break;
        }
        if (timeout != 0 && timer_get_ticks() >= deadline)
            break;
        if (timeout != 0)
            chan[sock].timed_waiters++;
        proc_sleep_intr(&chan[sock], &net_lk);
        if (timeout != 0)
            chan[sock].timed_waiters--;
    }
    spinlock_release(&net_lk);

    if (ret > 0 && uvm_copyout(myproc()->mm->pgtbl, dst, (uint64)page, ret) < 0)
        ret = NET_EINVAL;
    pmem_free((uint64)page, true);
    return ret;
}

void net_getinfo(netinfo_t *info)
{
    spinlock_acquire(&net_lk);
    rs_net_info(info);
    spinlock_release(&net_lk);
}

#else

void net_init(void) {}
void net_intr(void) {}
void net_timer_tick(void) {}
int net_open(uint32 type, file_t **pfile) { return NET_EINVAL; }
void net_close(int sock) {}
int64 net_bind(int sock, uint16 port) { return NET_EINVAL; }
int64 net_sendto(int sock, uint32 len, uint64 src, netaddr_t *to) { return NET_EINVAL; }
int64 net_recvfrom(int sock, uint32 len, uint64 dst, netaddr_t *from, uint64 timeout) { return NET_EINVAL; }
void net_getinfo(netinfo_t *info) { memset(info, 0, sizeof(*info)); }

#endif
