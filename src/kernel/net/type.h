/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
#pragma once
#include "../arch/type.h"

/* virtio-net: QEMU virt的第二个virtio-mmio设备 (第一个是磁盘) */
#define VIRTIO_NET_BASE 0x10002000
#define VIRTIO_NET_IRQ 2

/* 套接字类型 (sys_socket的参数) */
#define SOCK_ICMP 1
#define SOCK_UDP  2
#define SOCK_TCP  3

#define NET_NSOCK 32            // 套接字总数 (与Rust的N_SOCK一致)
#define NET_MSG_MAX 1480        // 一个报文最多携带的字节数 (MTU - IP头部)

/* 网络系统调用的错误码 (与用户态help.h、Rust的NetErr一致) */
#define NET_EINVAL  -1          // 参数错误
#define NET_EAGAIN  -2          // 超时, 没有数据
#define NET_EINTR   -3          // 等待被信号打断
#define NET_EUNREACH -4         // 没有网卡, 到不了这个地址
#define NET_EMSGSIZE -5         // 一个报文放不下
#define NET_EADDRINUSE -6       // 端口已经被占用
#define NET_EREFUSED -7         // 对方的端口没有人接收
#define NET_ERESET -8           // 连接被对方中断
#define NET_ETIMEDOUT -9        // 反复重传都没有回应
#define NET_ENOSPC -10          // 套接字或连接用完了

/* 地址: 整数都是主机字节序, 例如10.0.2.2是0x0a000202 */
typedef struct netaddr {
    uint32 ip;
    uint16 port;
    uint16 ttl;                 // 收到的报文的TTL (发送时忽略)
} netaddr_t;

typedef struct netinfo {
    uint32 ip, netmask, gateway, dns;
    uint8 mac[6];
    uint8 up;                   // 有网卡
    uint8 nsock;                // 正在使用的套接字数
    uint64 rx_frames, tx_frames, rx_dropped, tx_dropped;
    struct {
        uint32 ip;
        uint8 mac[6];
        uint8 state;            // 0 空闲, 1 等待应答, 2 有效
        uint8 pad;
    } arp[8];
} netinfo_t;
