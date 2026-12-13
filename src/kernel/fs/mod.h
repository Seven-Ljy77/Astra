#pragma once
#include "type.h"
#include "method.h"
#include "../lock/mod.h"
#include "../lib/mod.h"
#include "../mem/mod.h"

/*
    当前平台的磁盘设备: QEMU使用virtio-blk, VisionFive2使用SD卡
    两套驱动的接口一致, 内核其他部分只使用下面的名字
*/
#ifdef VISIONFIVE2
#define DISK_BASE   SDIO_BASE
#define DISK_IRQ    SDIO_IRQ
#define disk_init   sdio_disk_init
#define disk_rw     sdio_disk_rw
#define disk_intr   sdio_disk_intr
#else
#define DISK_BASE   VIRTIO_BASE
#define DISK_IRQ    VIRTIO_IRQ
#define disk_init   virtio_disk_init
#define disk_rw     virtio_disk_rw
#define disk_intr   virtio_disk_intr
#endif
