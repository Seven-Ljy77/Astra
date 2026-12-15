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
    bool stream;       // TCP套接字 (创建时设置, 之后不变)
} chan[NET_NSOCK];     // 每个套接字的等待位置

void net_init(void)
{
    spinlock_init(&net_lk, "net");
#ifndef LAB_SELFTEST
    const uint8 *mac = virtio_net_init();
    spinlock_acquire(&net_lk);
    rs_net_init(mac, (uint32)r_time()); // 没有随机数硬件, 用启动到现在的时间作种子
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

/* 把协议栈里的套接字包装成打开文件; sock是负的错误码时释放file并返回它 */
static int sock_install(file_t *file, int64 sock, uint32 type, file_t **pfile)
{
    if (sock < 0) {
        file_free_unused(file);
        return (int)sock;
    }
    chan[sock].stream = type == SOCK_TCP;
    file->readable = file->writbale = chan[sock].stream; // 其他类型的套接字不能用read/write
    file->type = FILE_TYPE_SOCK;
    file->sock = (int)sock;
    *pfile = file;
    return 0;
}

/* 新建套接字, 以打开文件的形式返回 */
int net_open(uint32 type, file_t **pfile)
{
    file_t *file = file_alloc();
    if (file == NULL)
        return NET_ENOSPC;
    spinlock_acquire(&net_lk);
    int sock = rs_net_open(type);
    spinlock_release(&net_lk);
    return sock_install(file, sock, type, pfile);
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

/*
    协议栈回答NET_EAGAIN时睡眠, 直到套接字有变化 (持有net_lk时调用)
    deadline是放弃的时刻 (滴答数), 0表示一直等
    返回0表示应当再试一次; 超时返回NET_EAGAIN, 有信号返回NET_EINTR
*/
static int64 wait_sock(int sock, uint64 deadline)
{
    if (proc_signal_pending(myproc())) {
        if (deadline == 0)
            proc_mark_interrupted(); // 被停止、继续之后重新等待
        return NET_EINTR;
    }
    if (deadline != 0 && timer_get_ticks() >= deadline)
        return NET_EAGAIN;
    if (deadline != 0)
        chan[sock].timed_waiters++;
    proc_sleep_intr(&chan[sock], &net_lk);
    if (deadline != 0)
        chan[sock].timed_waiters--;
    return 0;
}

static uint64 deadline_of(uint64 timeout)
{
    return timeout == 0 ? 0 : timer_get_ticks() + timeout;
}

/*
    发送。ICMP、UDP: 一个报文, 立即返回
    TCP: 逐页放进发送缓冲区, 满了就等对方确认; 出错或有信号时, 如果已经放进去一部分, 返回这部分的长度
*/
int64 net_sendto(int sock, uint32 len, uint64 src, netaddr_t *to)
{
    bool stream = chan[sock].stream;
    if (!stream && len > NET_MSG_MAX)
        return NET_EMSGSIZE;
    uint8 *page = pmem_alloc_reserve(true, 64);
    if (page == NULL)
        return NET_EINVAL;
    uint32 total = 0;
    int64 ret;
    do {
        uint32 n = MIN(len - total, (uint32)PGSIZE), off = 0;
        ret = NET_EINVAL;
        if (uvm_copyin(myproc()->mm->pgtbl, (uint64)page, src + total, n) < 0)
            break;
        spinlock_acquire(&net_lk);
        do {
            ret = rs_net_sendto(sock, page + off, n - off, to);
            if (ret >= 0)
                off += ret;
            else if (ret == NET_EAGAIN)
                ret = wait_sock(sock, 0);
        } while (stream && ret >= 0 && off < n);
        spinlock_release(&net_lk);
        total += off;
    } while (ret >= 0 && total < len);
    pmem_free((uint64)page, true);
    return total > 0 ? total : ret;
}

/* 接收一个报文 (TCP: 已经到达的数据, 对方不再发送时返回0); timeout是最多等待的滴答数, 0表示一直等 */
int64 net_recvfrom(int sock, uint32 len, uint64 dst, netaddr_t *from, uint64 timeout)
{
    uint8 *page = pmem_alloc_reserve(true, 64);
    if (page == NULL)
        return NET_EINVAL;
    int64 ret, stop = 0;
    spinlock_acquire(&net_lk);
    uint64 deadline = deadline_of(timeout);
    while ((ret = rs_net_recvfrom(sock, page, MIN(len, (uint32)PGSIZE), from)) == NET_EAGAIN && stop == 0)
        stop = wait_sock(sock, deadline);
    spinlock_release(&net_lk);
    if (stop != 0 && ret == NET_EAGAIN)
        ret = stop;

    if (ret > 0 && uvm_copyout(myproc()->mm->pgtbl, dst, (uint64)page, ret) < 0)
        ret = NET_EINVAL;
    pmem_free((uint64)page, true);
    return ret;
}

/* 连接对方, 建立之后返回0。超时或有信号时连接仍在继续, 可以用同样的地址再次调用 */
int64 net_connect(int sock, netaddr_t *to, uint64 timeout)
{
    int64 ret;
    spinlock_acquire(&net_lk);
    uint64 deadline = deadline_of(timeout);
    while ((ret = rs_net_connect(sock, to)) == NET_EAGAIN && (ret = wait_sock(sock, deadline)) == 0)
        ;
    spinlock_release(&net_lk);
    return ret;
}

int64 net_listen(int sock, uint32 backlog)
{
    spinlock_acquire(&net_lk);
    int64 ret = rs_net_listen(sock, backlog);
    spinlock_release(&net_lk);
    return ret;
}

/* 等待并取出一个新连接, 以打开文件的形式返回 */
int net_accept(int sock, netaddr_t *from, uint64 timeout, file_t **pfile)
{
    file_t *file = file_alloc();
    if (file == NULL)
        return NET_ENOSPC;
    int64 ret;
    spinlock_acquire(&net_lk);
    uint64 deadline = deadline_of(timeout);
    while ((ret = rs_net_accept(sock, from)) == NET_EAGAIN && (ret = wait_sock(sock, deadline)) == 0)
        ;
    spinlock_release(&net_lk);
    return sock_install(file, ret, SOCK_TCP, pfile);
}

int64 net_shutdown(int sock)
{
    spinlock_acquire(&net_lk);
    int64 ret = rs_net_shutdown(sock);
    spinlock_release(&net_lk);
    return ret;
}

/* TCP连接可以像管道一样用read/write操作, 所以能作为程序的标准输入输出; 出错时返回0 (看起来是文件结尾) */
uint32 net_read(int sock, uint32 len, uint64 dst)
{
    netaddr_t from;
    int64 n = chan[sock].stream && len > 0 ? net_recvfrom(sock, len, dst, &from, 0) : 0;
    return n > 0 ? n : 0;
}

uint32 net_write(int sock, uint32 len, uint64 src)
{
    netaddr_t to = {0};
    int64 n = chan[sock].stream && len > 0 ? net_sendto(sock, len, src, &to) : 0;
    return n > 0 ? n : 0;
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
int64 net_connect(int sock, netaddr_t *to, uint64 timeout) { return NET_EINVAL; }
int64 net_listen(int sock, uint32 backlog) { return NET_EINVAL; }
int net_accept(int sock, netaddr_t *from, uint64 timeout, file_t **pfile) { return NET_EINVAL; }
int64 net_shutdown(int sock) { return NET_EINVAL; }
uint32 net_read(int sock, uint32 len, uint64 dst) { return 0; }
uint32 net_write(int sock, uint32 len, uint64 src) { return 0; }
void net_getinfo(netinfo_t *info) { memset(info, 0, sizeof(*info)); }

#endif
