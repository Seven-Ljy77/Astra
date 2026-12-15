// 来源: 本项目原创，拓展十五（网络）。GPL v2。

//! 协议栈与 C 之间的接口 (C 侧声明在 src/kernel/net/method.h)
//!
//! 约定: 除 rs_net_init 外, 所有 rs_net_* 都要在持有 net_lk 时调用, 所以全局状态同一时刻只有一个使用者。

use core::cell::UnsafeCell;
use core::slice;

use super::arp::ARP_ENTRIES;
use super::socket::{Kind, NetAddr, N_SOCK};
use super::wire::{FRAME_MAX, MTU};
use super::{NetErr, Phy, Stack, Stats};
use crate::ffi;

/// 回环报文的队列长度
const LO_SLOTS: usize = 16;
/// 一次调用最多处理多少个回环报文; 剩下的留给下一次调用或时钟滴答, 避免长时间关着中断
const LO_BUDGET: usize = 64;

/// 发给本机的报文: 不经过网卡, 排队后再交给协议栈。不直接递归调用, 内核栈的用量是固定的
struct LoQueue {
    head: usize,
    count: usize,
    len: [usize; LO_SLOTS],
    data: [[u8; MTU]; LO_SLOTS],
}

struct Net {
    stack: Stack,
    lo: LoQueue,
    /// 正在处理的回环报文 (从队列里取出来, 处理时队列可以继续加入新的)
    cur: [u8; MTU],
}

struct NetCell(UnsafeCell<Net>);
// 安全性: 由 C 的 net_lk 保证互斥 (见文件开头的约定)
unsafe impl Sync for NetCell {}

static NET: NetCell = NetCell(UnsafeCell::new(Net {
    stack: Stack::new(),
    lo: LoQueue { head: 0, count: 0, len: [0; LO_SLOTS], data: [[0; MTU]; LO_SLOTS] },
    cur: [0; MTU],
}));

struct KernelPhy<'a> {
    lo: &'a mut LoQueue,
}

impl Phy for KernelPhy<'_> {
    fn tx(&mut self, frame: &[u8]) -> bool {
        // 安全性: frame 有效, C 一侧在返回之前拷贝完
        unsafe { ffi::virtio_net_tx(frame.as_ptr(), frame.len() as u32) }
    }

    fn loopback(&mut self, packet: &[u8]) -> bool {
        if self.lo.count == LO_SLOTS || packet.len() > MTU {
            return false;
        }
        let i = (self.lo.head + self.lo.count) % LO_SLOTS;
        self.lo.data[i][..packet.len()].copy_from_slice(packet);
        self.lo.len[i] = packet.len();
        self.lo.count += 1;
        true
    }

    fn wake(&mut self, sock: usize) {
        unsafe { ffi::net_wake(sock as i32) }
    }
}

/// 当前时间 (毫秒): QEMU virt 的 time 寄存器频率是 10MHz
fn now_ms() -> u64 {
    let t: u64;
    unsafe { core::arch::asm!("rdtime {}", out(reg) t, options(nomem, nostack)) };
    t / 10_000
}

/// 进入协议栈: 更新时间, 执行 f, 然后处理 f 产生的回环报文
/// 安全性: 调用者持有 net_lk
unsafe fn with_net<R>(f: impl FnOnce(&mut Stack, &mut KernelPhy) -> R) -> R {
    let net = &mut *NET.0.get();
    net.stack.now = now_ms();
    let r = f(&mut net.stack, &mut KernelPhy { lo: &mut net.lo });
    for _ in 0..LO_BUDGET {
        if net.lo.count == 0 {
            break;
        }
        let i = net.lo.head;
        let n = net.lo.len[i];
        net.cur[..n].copy_from_slice(&net.lo.data[i][..n]);
        net.lo.head = (i + 1) % LO_SLOTS;
        net.lo.count -= 1;
        if !net.stack.input_ip(&mut KernelPhy { lo: &mut net.lo }, &net.cur[..n], true) {
            net.stack.stats.rx_dropped += 1;
        }
    }
    r
}

fn code(r: Result<usize, NetErr>) -> i64 {
    match r {
        Ok(n) => n as i64,
        Err(e) => e as i32 as i64,
    }
}

/// mac 指向 6 个字节; 没有网卡时为 NULL。seed 用来让 TCP 的初始序号不容易猜到
#[no_mangle]
pub unsafe extern "C" fn rs_net_init(mac: *const u8, seed: u32) {
    let mac = if mac.is_null() {
        None
    } else {
        let mut m = [0; 6];
        m.copy_from_slice(slice::from_raw_parts(mac, 6));
        Some(m)
    };
    with_net(|s, _| {
        s.init(mac);
        s.tcp_seed(seed);
    });
}

/// 网卡收到的一帧 (不含 virtio 头部)
#[no_mangle]
pub unsafe extern "C" fn rs_net_input(frame: *const u8, len: u32) {
    let frame = slice::from_raw_parts(frame, (len as usize).min(FRAME_MAX));
    with_net(|s, phy| s.input(phy, frame));
}

#[no_mangle]
pub unsafe extern "C" fn rs_net_tick() {
    with_net(|s, phy| s.tick(phy));
}

/// 新建套接字, 返回编号 (0 ~ NET_NSOCK-1), 失败返回负数
#[no_mangle]
pub unsafe extern "C" fn rs_net_open(kind: u32) -> i32 {
    let kind = match kind {
        1 => Kind::Icmp,
        2 => Kind::Udp,
        3 => Kind::Tcp,
        _ => return NetErr::Invalid as i32,
    };
    with_net(|s, _| s.socks.open(kind)).map_or(NetErr::Invalid as i32, |i| i as i32)
}

#[no_mangle]
pub unsafe extern "C" fn rs_net_close(sock: i32) {
    with_net(|s, phy| s.close(phy, sock as usize));
}

/// 返回绑定后的端口号, 失败返回负数
#[no_mangle]
pub unsafe extern "C" fn rs_net_bind(sock: i32, port: u16) -> i64 {
    code(with_net(|s, _| s.bind(sock as usize, port)))
}

#[no_mangle]
pub unsafe extern "C" fn rs_net_sendto(sock: i32, buf: *const u8, len: u32, to: *const NetAddr) -> i64 {
    let data = slice::from_raw_parts(buf, len as usize);
    code(with_net(|s, phy| s.send_to(phy, sock as usize, data, *to)))
}

/// 没有报文时返回 NET_EAGAIN, 由 C 一侧睡眠后重试
#[no_mangle]
pub unsafe extern "C" fn rs_net_recvfrom(sock: i32, buf: *mut u8, cap: u32, from: *mut NetAddr) -> i64 {
    let buf = slice::from_raw_parts_mut(buf, cap as usize);
    code(with_net(|s, phy| s.recv_from(phy, sock as usize, buf, &mut *from)))
}

/// 连接建立之前返回 NET_EAGAIN, 由 C 一侧睡眠后用同样的参数再次调用
#[no_mangle]
pub unsafe extern "C" fn rs_net_connect(sock: i32, to: *const NetAddr) -> i64 {
    let mut r = with_net(|s, phy| s.tcp_connect(phy, sock as usize, *to));
    if r == Err(NetErr::Again) {
        // 对方是本机时, 回答在 with_net 返回之前就处理完了, 那次唤醒早于 C 一侧的睡眠: 再看一次结果
        r = with_net(|s, phy| s.tcp_connect(phy, sock as usize, *to));
    }
    code(r)
}

#[no_mangle]
pub unsafe extern "C" fn rs_net_listen(sock: i32, backlog: u32) -> i64 {
    code(with_net(|s, _| s.tcp_listen(sock as usize, backlog as usize)))
}

/// 返回新连接的套接字编号; 还没有连接时返回 NET_EAGAIN
#[no_mangle]
pub unsafe extern "C" fn rs_net_accept(sock: i32, from: *mut NetAddr) -> i64 {
    code(with_net(|s, _| s.tcp_accept(sock as usize, &mut *from)))
}

#[no_mangle]
pub unsafe extern "C" fn rs_net_shutdown(sock: i32) -> i64 {
    code(with_net(|s, phy| s.tcp_shutdown(phy, sock as usize)))
}

/// 与 C 的 netinfo_t 布局一致
#[repr(C)]
pub struct NetInfo {
    ip: u32,
    mask: u32,
    gateway: u32,
    dns: u32,
    mac: [u8; 6],
    up: u8,
    nsock: u8,
    stats: Stats,
    arp: [ArpInfo; ARP_ENTRIES],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ArpInfo {
    ip: u32,
    mac: [u8; 6],
    state: u8,
    _pad: u8,
}

const _: () = assert!(core::mem::size_of::<NetInfo>() == 24 + 32 + 12 * ARP_ENTRIES);
const _: () = assert!(core::mem::size_of::<NetAddr>() == 8);
const _: () = assert!(N_SOCK == 32); // NET_NSOCK

#[no_mangle]
pub unsafe extern "C" fn rs_net_info(out: *mut NetInfo) {
    let net = &*NET.0.get();
    let (c, out) = (&net.stack.cfg, &mut *out);
    out.ip = c.ip;
    out.mask = c.mask;
    out.gateway = c.gateway;
    out.dns = c.dns;
    out.mac = c.mac;
    out.up = c.up as u8;
    out.nsock = net.stack.socks.socks.iter().filter(|s| s.kind != Kind::Free).count() as u8;
    out.stats = net.stack.stats;
    for (o, e) in out.arp.iter_mut().zip(net.stack.arp.entries.iter()) {
        *o = ArpInfo { ip: e.ip, mac: e.mac, state: e.state, _pad: 0 };
    }
}
