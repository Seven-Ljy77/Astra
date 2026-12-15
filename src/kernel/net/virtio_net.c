/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: virtio 1.1 规范（旧版 MMIO 接口、5.1 节网络设备）。
 */
/*
    virtio网卡驱动

    两个队列: 0号接收, 1号发送。每个队列有NET_BUFS个固定的缓冲区, 第i个缓冲区固定使用
    第2i、2i+1号描述符 (10字节的virtio头部 + 帧的内容), 所以不需要分配描述符。
    接收: 启动时把全部缓冲区交给设备; 设备填好一个就发中断, 内容处理完立刻交还。
    发送: 把帧拷贝到缓冲区就返回, 不等待完成, 也不要完成中断; 下一次发送时回收设备已经发完的缓冲区。
          缓冲区用尽时丢弃这一帧 —— IP允许丢包, 这样发送永远不需要睡眠, 可以在中断里进行。
    并发: 全部由net.c的net_lk保护。
*/
#include "mod.h"
#include "../fs/mod.h"
#include "../lib/mod.h"
#include "../mem/mod.h"

#ifdef ASTRA_RUST

#define NR(r) ((volatile uint32 *)(VIRTIO_NET_BASE + (r)))

#define NET_BUFS 16                  // 每个队列的缓冲区数
#define QNUM (2 * NET_BUFS)          // 每个队列的描述符数 (必须是2的幂)
#define VIRTIO_NET_F_MAC 5           // 设备配置中有以太网地址
#define VIRTIO_NET_CONFIG 0x100      // 设备配置在寄存器区的位置 (开头6字节是以太网地址)
#define VRING_AVAIL_F_NO_INTERRUPT 1 // 处理完描述符后不用发中断
#define HDR_LEN 10                   // struct virtio_net_hdr (没有协商MRG_RXBUF); 没有使用任何卸载功能, 内容全为0
#define BUF_LEN 1526                 // 一帧最多1514字节, 留一点余量

enum { RXQ, TXQ };

typedef struct netq {
    // 旧版virtio要求队列在物理上连续: 第一页是描述符表和avail环, 第二页是used环
    uint8 pages[2 * PGSIZE] __attribute__((aligned(PGSIZE)));
    uint8 hdr[NET_BUFS][16];
    uint8 buf[NET_BUFS][2048];
    vring_desc_t *desc;
    volatile uint16 *avail;          // [0] flags, [1] idx, [2...] 环
    volatile uint16 *used;           // [0] flags, [1] idx, 之后是环
    volatile vring_used_elem_t *used_ring;
    uint16 used_seen;                // 已经处理到used环的哪里 (与idx一样自由增长)
} netq_t;

static netq_t queue[2];
static bool tx_busy[NET_BUFS];       // 缓冲区已交给设备
static uint8 net_mac[6];
static bool present;

static void queue_init(int n, uint16 desc_flags)
{
    netq_t *q = &queue[n];
    q->desc = (vring_desc_t *)q->pages;
    q->avail = (uint16 *)(q->pages + QNUM * sizeof(vring_desc_t));
    q->used = (uint16 *)(q->pages + PGSIZE);
    q->used_ring = (vring_used_elem_t *)(q->pages + PGSIZE + 4);
    for (int i = 0; i < NET_BUFS; i++) {
        q->desc[2 * i] = (vring_desc_t){(uint64)q->hdr[i], HDR_LEN, desc_flags | VRING_DESC_F_NEXT, 2 * i + 1};
        q->desc[2 * i + 1] = (vring_desc_t){(uint64)q->buf[i], BUF_LEN, desc_flags, 0};
    }
    assert((uint64)q->pages % PGSIZE == 0, "virtio_net: queue not aligned");
    *NR(VIRTIO_MMIO_QUEUE_SEL) = n;
    assert(*NR(VIRTIO_MMIO_QUEUE_NUM_MAX) >= QNUM, "virtio_net: queue too short");
    *NR(VIRTIO_MMIO_QUEUE_NUM) = QNUM;
    *NR(VIRTIO_MMIO_QUEUE_ALIGN) = PGSIZE;
    *NR(VIRTIO_MMIO_QUEUE_PFN) = (uint64)q->pages / PGSIZE;
}

/* 把第i个缓冲区交给设备 (调用者随后通知设备) */
static void queue_submit(netq_t *q, int i)
{
    q->avail[2 + q->avail[1] % QNUM] = 2 * i;
    __sync_synchronize(); // 设备看到新的idx时, 一定能看到环和描述符的内容
    q->avail[1]++;
    __sync_synchronize();
}

/* 取一个设备用完的缓冲区, 没有返回-1; len是设备写入的字节数 */
static int queue_complete(netq_t *q, uint32 *len)
{
    if (q->used_seen == q->used[1])
        return -1;
    __sync_synchronize();
    volatile vring_used_elem_t *e = &q->used_ring[q->used_seen % QNUM];
    q->used_seen++;
    *len = e->len;
    assert(e->id < QNUM, "virtio_net: bad descriptor id");
    return e->id / 2;
}

const uint8 *virtio_net_init(void)
{
    if (*NR(VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 || *NR(VIRTIO_MMIO_VERSION) != 1 ||
        *NR(VIRTIO_MMIO_DEVICE_ID) != 1)
        return NULL; // 这个位置没有设备, 或者不是网卡

    uint32 status = 0;
    *NR(VIRTIO_MMIO_STATUS) = status; // 复位
    status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
    *NR(VIRTIO_MMIO_STATUS) = status;
    status |= VIRTIO_CONFIG_S_DRIVER;
    *NR(VIRTIO_MMIO_STATUS) = status;

    // 只用最基本的功能: 校验和由协议栈计算, 不使用分段卸载和合并接收缓冲区
    if (!(*NR(VIRTIO_MMIO_DEVICE_FEATURES) & (1u << VIRTIO_NET_F_MAC)))
        return NULL;
    *NR(VIRTIO_MMIO_DRIVER_FEATURES) = 1u << VIRTIO_NET_F_MAC;

    *NR(VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;
    queue_init(RXQ, VRING_DESC_F_WRITE);
    queue_init(TXQ, 0);
    queue[TXQ].avail[0] = VRING_AVAIL_F_NO_INTERRUPT;

    for (int i = 0; i < 6; i++)
        net_mac[i] = *(volatile uint8 *)(uint64)(VIRTIO_NET_BASE + VIRTIO_NET_CONFIG + i);

    *NR(VIRTIO_MMIO_STATUS) = status | VIRTIO_CONFIG_S_DRIVER_OK;
    present = true;
    return net_mac;
}

void virtio_net_start(void)
{
    if (!present)
        return;
    for (int i = 0; i < NET_BUFS; i++)
        queue_submit(&queue[RXQ], i);
    *NR(VIRTIO_MMIO_QUEUE_NOTIFY) = RXQ;
}

bool virtio_net_tx(const uint8 *frame, uint32 len)
{
    netq_t *q = &queue[TXQ];
    if (!present || len > BUF_LEN)
        return false;

    uint32 unused;
    int i;
    while ((i = queue_complete(q, &unused)) >= 0)
        tx_busy[i] = false;
    for (i = 0; i < NET_BUFS && tx_busy[i]; i++)
        ;
    if (i == NET_BUFS)
        return false;

    tx_busy[i] = true;
    memmove(q->buf[i], frame, len);
    q->desc[2 * i + 1].len = len;
    queue_submit(q, i);
    *NR(VIRTIO_MMIO_QUEUE_NOTIFY) = TXQ;
    return true;
}

void virtio_net_poll(void)
{
    if (!present)
        return;
    // 先应答中断再处理: 应答之后到达的帧会触发新的中断, 不会漏掉 (与磁盘驱动相同)
    *NR(VIRTIO_MMIO_INTERRUPT_ACK) = *NR(VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;
    __sync_synchronize();

    netq_t *q = &queue[RXQ];
    uint32 len;
    int i;
    bool any = false;
    while ((i = queue_complete(q, &len)) >= 0) {
        if (len > HDR_LEN && len <= HDR_LEN + BUF_LEN)
            rs_net_input(q->buf[i], len - HDR_LEN);
        queue_submit(q, i);
        any = true;
    }
    if (any)
        *NR(VIRTIO_MMIO_QUEUE_NOTIFY) = RXQ;
}

#endif
