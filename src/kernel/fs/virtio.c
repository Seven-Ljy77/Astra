/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab7 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 * virtio 块设备驱动的结构（描述符环、alloc_desc、中断完成）与 MIT xv6 的 virtio_disk.c 相同（MIT License）。
 */
#include "mod.h"
#include "../trap/mod.h"
#include "../proc/mod.h"

static __attribute__((aligned(PGSIZE))) disk_t disk;

/* 初始化虚拟磁盘 */
void virtio_disk_init()
{
    uint32 status = 0;

    spinlock_init(&disk.vdisk_lock, "virtio_disk");

    if (*R(VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 ||
        *R(VIRTIO_MMIO_VERSION) != 1 ||
        *R(VIRTIO_MMIO_DEVICE_ID) != 2 ||
        *R(VIRTIO_MMIO_VENDOR_ID) != 0x554d4551) {
        panic("could not find virtio disk");
    }

    status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
    *R(VIRTIO_MMIO_STATUS) = status;

    status |= VIRTIO_CONFIG_S_DRIVER;
    *R(VIRTIO_MMIO_STATUS) = status;

    // negotiate features
    uint64 features = *R(VIRTIO_MMIO_DEVICE_FEATURES);
    features &= ~(1 << VIRTIO_BLK_F_RO);
    features &= ~(1 << VIRTIO_BLK_F_SCSI);
    features &= ~(1 << VIRTIO_BLK_F_CONFIG_WCE);
    features &= ~(1 << VIRTIO_BLK_F_MQ);
    features &= ~(1 << VIRTIO_F_ANY_LAYOUT);
    features &= ~(1 << VIRTIO_RING_F_EVENT_IDX);
    features &= ~(1 << VIRTIO_RING_F_INDIRECT_DESC);
    *R(VIRTIO_MMIO_DRIVER_FEATURES) = features;

    // tell device that feature negotiation is complete.
    status |= VIRTIO_CONFIG_S_FEATURES_OK;
    *R(VIRTIO_MMIO_STATUS) = status;

    // tell device we're completely ready.
    status |= VIRTIO_CONFIG_S_DRIVER_OK;
    *R(VIRTIO_MMIO_STATUS) = status;

    *R(VIRTIO_MMIO_GUEST_PAGE_SIZE) = PGSIZE;

    // initialize queue 0.
    *R(VIRTIO_MMIO_QUEUE_SEL) = 0;
    uint32 max = *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
    if (max == 0)
        panic("virtio disk has no queue 0");
    if (max < VIRTIO_NUM)
        panic("virtio disk max queue too short");
    *R(VIRTIO_MMIO_QUEUE_NUM) = VIRTIO_NUM;
    memset(disk.pages, 0, sizeof(disk.pages));
    *R(VIRTIO_MMIO_QUEUE_PFN) = ((uint64)disk.pages) >> 12;

    // desc = pages -- num * VRingDesc
    // avail = pages + 0x40 -- 2 * uint16, then num * uint16
    // used = pages + 4096 -- 2 * uint16, then num * vRingUsedElem

    // disk.pages (共 2 页，连续 8192 字节)
    // │
    // ├─ Page 0 (0 ~ 4095)
    // │   ├─ desc[NUM]   (NUM 个 VRingDesc，描述 I/O 缓冲区)
    // │   └─ avail ring  (驱动提交给设备的请求队列)
    // │
    // └─ Page 1 (4096 ~ 8191)
    //     └─ used ring   (设备完成请求后填入的队列)

    disk.desc = (vring_desc_t*)disk.pages;
    disk.avail = (uint16*)(((char *)disk.desc) + VIRTIO_NUM * sizeof(vring_desc_t));
    disk.used = (used_area_t*)(disk.pages + PGSIZE);

    for (int i = 0; i < VIRTIO_NUM; i++)
        disk.free[i] = 1;
}

static int alloc_desc()
{
    for (int i = 0; i < VIRTIO_NUM; i++)
    {
        if (disk.free[i])
        {
            disk.free[i] = 0;
            return i;
        }
    }
    return -1;
}

static void free_desc(int i)
{
    if (i >= VIRTIO_NUM)
        panic("virtio_disk_intr 1");
    if (disk.free[i])
        panic("virtio_disk_intr 2");
    disk.desc[i].addr = 0;
    disk.free[i] = 1;
    proc_wakeup(&disk.free[0]);
}

static void free_chain(int i)
{
    while (1)
    {
        free_desc(i);
        if (disk.desc[i].flags & VRING_DESC_F_NEXT)
            i = disk.desc[i].next;
        else
            break;
    }
}

static int alloc3_desc(int *idx)
{
    for (int i = 0; i < 3; i++)
    {
        idx[i] = alloc_desc();
        if (idx[i] < 0) {
            for (int j = 0; j < i; j++)
                free_desc(idx[j]);
            return -1;
        }
    }
    return 0;
}

/* 请求计数 (sys_fsstat使用, Astra拓展九) */
static uint64 stat_reads, stat_writes;

void virtio_get_stat(uint64 *reads, uint64 *writes)
{
    *reads = __atomic_load_n(&stat_reads, __ATOMIC_RELAXED);
    *writes = __atomic_load_n(&stat_writes, __ATOMIC_RELAXED);
}

/*
    断电实验 (Astra拓展九, 只在CRASH=1时编译): 再允许nwrites次写盘, 之后的写请求全部"丢失",
    发出写请求的进程永远停在这里, 相当于在这一刻断电。磁盘映像里留下的就是断电时的状态,
    由宿主机上的fsck检查, 或者用make run-keep重启后由内核重放日志。
*/
#ifdef FS_CRASH
static volatile int crash_left = -1;   // -1: 没有设置断电点

int virtio_crash_arm(int nwrites)
{
    crash_left = nwrites;
    return 0;
}

static void crash_point(void)
{
    if (crash_left < 0)
        return;
    if (__atomic_fetch_sub(&crash_left, 1, __ATOMIC_SEQ_CST) > 0)
        return;
    crash_left = 0;
    static int reported = 0;
    if (__atomic_exchange_n(&reported, 1, __ATOMIC_SEQ_CST) == 0)
        printf("crash: simulated power loss (no more disk writes)\n");
    while (1)
        ;
}
#else
int virtio_crash_arm(int nwrites)
{
    (void)nwrites;
    return -1;
}
#endif

/* 基于buffer的block读写操作 */
void virtio_disk_rw(buffer_t *b, bool write)
{
    uint64 sector = b->block_num * (BLOCK_SIZE / 512);

#ifdef FS_CRASH
    if (write)
        crash_point();
#endif
    __atomic_fetch_add(write ? &stat_writes : &stat_reads, 1, __ATOMIC_RELAXED);

    spinlock_acquire(&disk.vdisk_lock);

    // the spec says that legacy block operations use three
    // descriptors: one for type/reserved/sector, one for
    // the data, one for a 1-byte status result.

    // allocate the three descriptors.
    int idx[3];
    while (1)
    {
        if (alloc3_desc(idx) == 0)
            break;

        proc_sleep(&disk.free[0], &disk.vdisk_lock);
    }

    // format the three descriptors.
    // qemu's virtio-blk.c reads them.

    // 内核栈的两页物理上不一定相邻, 所以按16字节对齐, 保证它不会跨页 (只翻译一次地址)
    struct virtio_blk_outhdr {
        uint32 type;
        uint32 reserved;
        uint64 sector;
    } __attribute__((aligned(16))) buf0;

    if (write)
        buf0.type = VIRTIO_BLK_T_OUT; // write the disk
    else
        buf0.type = VIRTIO_BLK_T_IN; // read the disk
    buf0.reserved = 0;
    buf0.sector = sector;

    // buf0 is on a kernel stack, which is not direct mapped,
    // thus the call to kvmpa().
    uint64 addr = ALIGN_DOWN((uint64)&buf0, PGSIZE);
    uint64 off = ((uint64)&buf0) % PGSIZE;
    pte_t *pte = vm_getpte(NULL, addr, false);

    disk.desc[idx[0]].addr = (uint64)PTE_TO_PA(*pte) + off;
    disk.desc[idx[0]].len = sizeof(buf0);
    disk.desc[idx[0]].flags = VRING_DESC_F_NEXT;
    disk.desc[idx[0]].next = idx[1];

    disk.desc[idx[1]].addr = (uint64)b->data;
    disk.desc[idx[1]].len = BLOCK_SIZE;
    if (write)
        disk.desc[idx[1]].flags = 0; // device reads b->data
    else
        disk.desc[idx[1]].flags = VRING_DESC_F_WRITE; // device writes b->data
    disk.desc[idx[1]].flags |= VRING_DESC_F_NEXT;
    disk.desc[idx[1]].next = idx[2];

    disk.info[idx[0]].status = 0;
    disk.desc[idx[2]].addr = (uint64)&disk.info[idx[0]].status;
    disk.desc[idx[2]].len = 1;
    disk.desc[idx[2]].flags = VRING_DESC_F_WRITE; // device writes the status
    disk.desc[idx[2]].next = 0;

    // record for virtio_disk_intr().
    b->disk = true;
    disk.info[idx[0]].b = b;

    // avail[0] is flags
    // avail[1] tells the device how far to look in avail[2...].
    // avail[2...] are desc[] indices the device should process.
    // we only tell device the first index in our chain of descriptors.
    disk.avail[2 + (disk.avail[1] % VIRTIO_NUM)] = idx[0];
    __sync_synchronize();
    disk.avail[1] = disk.avail[1] + 1;

    *R(VIRTIO_MMIO_QUEUE_NOTIFY) = 0; // value is queue number

    // Wait for virtio_disk_intr() to say request has finished.
    while (b->disk == true)
        proc_sleep(b, &disk.vdisk_lock);

    disk.info[idx[0]].b = 0;
    free_chain(idx[0]);

    spinlock_release(&disk.vdisk_lock);
}

/* 磁盘中断处理 */
void virtio_disk_intr()
{
    spinlock_acquire(&disk.vdisk_lock);

    /*
        先应答中断, 再处理已完成的请求 (与新版 xv6 相同)。
        原来的顺序是"处理完 used 环之后再应答": 如果在两者之间又有一个请求完成, 设备为它发出的中断
        会被这次应答一起清掉, 而它又没有被处理 —— 等待它的进程永远睡下去。
        只有两个请求同时在途时才会发生 (两个核同时读写磁盘), 断电实验之后的回归 (test_15, FSLOG=0) 中
        约 3/8 的概率卡在两个进程同时写文件的地方。
        应答之后再完成的请求会触发新的中断, 不会丢失。
    */
    *R(VIRTIO_MMIO_INTERRUPT_ACK) = *R(VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;
    __sync_synchronize(); /* 设备写的 used 环要在应答之后读 */

    while ((disk.used_idx % VIRTIO_NUM) != (disk.used->id % VIRTIO_NUM))
    {
        __sync_synchronize();
        int id = disk.used->elems[disk.used_idx].id;

        if (disk.info[id].status != 0)
            panic("virtio_disk_intr status");

        disk.info[id].b->disk = false; // disk is done with buf
        proc_wakeup(disk.info[id].b);

        disk.used_idx = (disk.used_idx + 1) % VIRTIO_NUM;
    }

    spinlock_release(&disk.vdisk_lock);
}