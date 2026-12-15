// 来源: 本项目原创，拓展五（Rust 模块接入）。GPL v2。

//! Rust 调用 C 的接口声明 (C -> Rust 方向见 lib.rs 里的 #[no_mangle] 函数)
//!
//! 这里只声明真正用到的 C 函数, 签名必须与 src/kernel/lib/method.h 保持一致。
//! 所有调用都是 unsafe 的: 编译器无法检查 C 一侧的约定, 由调用者保证参数合法。

extern "C" {
    /// lib/print.c: 内核 printf, 内部持有 print_lk, 一次调用的输出不会被别的核打断
    pub fn printf(fmt: *const u8, ...);

    /// lib/print.c: 打印信息后停机, 永不返回
    #[link_name = "panic"]
    pub fn c_panic(msg: *const u8) -> !;

    /// net/virtio_net.c: 把一帧拷贝到网卡的发送队列; 队列满或没有网卡时返回 false
    pub fn virtio_net_tx(frame: *const u8, len: u32) -> bool;

    /// net/net.c: 唤醒在套接字上等待的进程
    pub fn net_wake(sock: i32);
}
