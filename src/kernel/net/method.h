/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 */
#pragma once

typedef struct file file_t;

/* virtio_net.c: 网卡驱动 (除初始化外都在持有net_lk时调用) */

const uint8 *virtio_net_init(void);                 // 返回网卡的以太网地址, 没有网卡返回NULL
void virtio_net_start(void);                        // 交出接收缓冲区, 开始收包
bool virtio_net_tx(const uint8 *frame, uint32 len); // 发送一帧 (拷贝后立即返回), 队列满时丢弃并返回false
void virtio_net_poll(void);                         // 处理收到的帧

/* net.c: 协议栈与内核其他部分的连接 */

void net_init(void);
void net_intr(void);        // 网卡中断
void net_timer_tick(void);  // 时钟滴答
void net_wake(int sock);    // 唤醒等待这个套接字的进程 (Rust调用)
int net_open(uint32 type, file_t **pfile);
void net_close(int sock);
int64 net_bind(int sock, uint16 port);
int64 net_sendto(int sock, uint32 len, uint64 src, netaddr_t *to); // TCP: 全部放进发送缓冲区才返回
int64 net_recvfrom(int sock, uint32 len, uint64 dst, netaddr_t *from, uint64 timeout);
int64 net_connect(int sock, netaddr_t *to, uint64 timeout);
int64 net_listen(int sock, uint32 backlog);
int net_accept(int sock, netaddr_t *from, uint64 timeout, file_t **pfile);
int64 net_shutdown(int sock);
uint32 net_read(int sock, uint32 len, uint64 dst);  // 用read/write操作TCP连接
uint32 net_write(int sock, uint32 len, uint64 src);
void net_getinfo(netinfo_t *info);

/* src/kernel/rust/src/net/capi.rs: 协议栈 (持有net_lk时调用) */

void rs_net_init(const uint8 *mac, uint32 seed);
void rs_net_input(const uint8 *frame, uint32 len);
void rs_net_tick(void);
int rs_net_open(uint32 type);
void rs_net_close(int sock);
int64 rs_net_bind(int sock, uint16 port);
int64 rs_net_sendto(int sock, const uint8 *buf, uint32 len, const netaddr_t *to);
int64 rs_net_recvfrom(int sock, uint8 *buf, uint32 cap, netaddr_t *from);
int64 rs_net_connect(int sock, const netaddr_t *to);
int64 rs_net_listen(int sock, uint32 backlog);
int64 rs_net_accept(int sock, netaddr_t *from);
int64 rs_net_shutdown(int sock);
void rs_net_info(netinfo_t *info);
