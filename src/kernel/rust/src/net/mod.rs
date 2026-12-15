// 来源: 本项目原创，拓展十五（网络）。GPL v2。
// 参考: RFC 791 (IPv4)、RFC 792 (ICMP)、RFC 768 (UDP)、RFC 9293 (TCP, 见 tcp.rs)、RFC 1122 (主机的要求)。

//! 网络协议栈 (Astra 拓展)
//!
//! 分工与 ELF 解析相同: C 负责硬件、锁、睡眠唤醒和用户内存的拷贝 (src/kernel/net/),
//! Rust 负责协议: 解析外面来的不可信字节、维护状态、组装要发送的报文。
//!
//! `Stack` 不直接接触硬件: 要发送的帧、要唤醒的套接字都通过 `Phy` 交出去, 当前时间由调用者设置。
//! 所以它可以在宿主机上用 cargo test 测试, 对面用一个假的网卡。
//!
//! 并发: 整个协议栈由 C 的 net_lk 保护, 同一时刻只有一个核在里面; 这里不睡眠, 也不申请内存。

pub mod arp;
#[cfg(not(test))]
mod capi;
pub mod socket;
pub mod tcp;
#[cfg(test)]
mod tests;
pub mod wire;

use arp::{ArpCache, Lookup};
use socket::{Kind, NetAddr, SocketTable, PKT_MAX};
use tcp::Tcp;
use wire::*;

/// 协议栈对外的出口
pub trait Phy {
    /// 从网卡发送一帧; 网卡忙时可以丢弃, 返回 false
    fn tx(&mut self, frame: &[u8]) -> bool;
    /// 发给本机的 IP 报文: 排队, 稍后交回 Stack::input_ip
    fn loopback(&mut self, packet: &[u8]) -> bool;
    /// 套接字上有新的数据或状态变化: 唤醒等待它的进程
    fn wake(&mut self, sock: usize);
}

/// 返回给 C 的错误码 (与 net/type.h、help.h 中的 NET_E* 一致)
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
pub enum NetErr {
    Invalid = -1,
    Again = -2,      // 现在没有数据 (C 一侧据此睡眠, 超时后把它返回给用户)
    Unreachable = -4, // 没有网卡, 到不了这个地址
    TooBig = -5,     // 一个报文放不下
    AddrInUse = -6,  // 端口已经被占用
    Refused = -7,    // 对方的端口没有人接收
    Reset = -8,      // 连接被对方中断
    TimedOut = -9,   // 反复重传都没有回应
    NoSpace = -10,   // 套接字或连接用完了
}

/// 计数器 (与 C 的 netstat_t 布局一致)
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Stats {
    pub rx_frames: u64,
    pub tx_frames: u64,
    pub rx_dropped: u64, // 格式错误、不是发给本机、没有接收者、缓冲区满
    pub tx_dropped: u64,
}

pub struct Config {
    pub up: bool, // 有网卡
    pub mac: [u8; 6],
    pub ip: u32,
    pub mask: u32,
    pub gateway: u32,
    pub dns: u32,
}

pub const LOCALHOST: u32 = 0x7f00_0001;
const DEFAULT_TTL: u8 = 64;
const L4: usize = ETH_HLEN + IP_HLEN; // 传输层在发送缓冲区中的位置

const ICMP_ECHO_REPLY: u8 = 0;
const ICMP_UNREACHABLE: u8 = 3;
const ICMP_ECHO: u8 = 8;
const ICMP_TIME_EXCEEDED: u8 = 11;

fn is_loopback(ip: u32) -> bool {
    ip >> 24 == 127
}

pub struct Stack {
    pub cfg: Config,
    pub stats: Stats,
    pub arp: ArpCache,
    pub socks: SocketTable,
    pub tcp: Tcp,
    /// 当前时间 (毫秒), 由调用者在每次进入协议栈之前设置
    pub now: u64,
    ip_id: u16,
    /// 正在组装的帧: 先写好传输层, 再由 send_ip 补上 IP 和以太网头部
    tx: [u8; FRAME_MAX],
}

impl Stack {
    pub const fn new() -> Self {
        Stack {
            cfg: Config { up: false, mac: [0; 6], ip: 0, mask: 0, gateway: 0, dns: 0 },
            stats: Stats { rx_frames: 0, tx_frames: 0, rx_dropped: 0, tx_dropped: 0 },
            arp: ArpCache::new(),
            socks: SocketTable::new(),
            tcp: Tcp::new(),
            now: 0,
            ip_id: 0,
            tx: [0; FRAME_MAX],
        }
    }

    /// mac 为 None 表示没有网卡, 只能使用回环地址
    pub fn init(&mut self, mac: Option<[u8; 6]>) {
        self.socks.init();
        if let Some(mac) = mac {
            // QEMU 用户态网络的固定配置
            self.cfg = Config {
                up: true,
                mac,
                ip: 0x0a00_020f,      // 10.0.2.15
                mask: 0xffff_ff00,
                gateway: 0x0a00_0202, // 10.0.2.2
                dns: 0x0a00_0203,     // 10.0.2.3
            };
        }
    }

    fn is_local(&self, ip: u32) -> bool {
        is_loopback(ip) || (self.cfg.up && ip == self.cfg.ip)
    }

    /* ---------------- 接收 ---------------- */

    /// 网卡收到一帧
    pub fn input(&mut self, phy: &mut dyn Phy, frame: &[u8]) {
        self.stats.rx_frames += 1;
        if !self.input_frame(phy, frame) {
            self.stats.rx_dropped += 1;
        }
    }

    fn input_frame(&mut self, phy: &mut dyn Phy, frame: &[u8]) -> bool {
        if frame.len() < ETH_HLEN {
            return false;
        }
        let dst = get_mac(frame, 0);
        if dst != self.cfg.mac && dst != BROADCAST_MAC {
            return false;
        }
        match get16(frame, 12) {
            ETHERTYPE_ARP => self.input_arp(phy, &frame[ETH_HLEN..]),
            ETHERTYPE_IP => self.input_ip(phy, &frame[ETH_HLEN..], false),
            _ => false,
        }
    }

    fn input_arp(&mut self, phy: &mut dyn Phy, b: &[u8]) -> bool {
        // 硬件类型以太网、协议类型 IPv4、地址长度 6 和 4
        if b.len() < 28 || get16(b, 0) != 1 || get16(b, 2) != ETHERTYPE_IP || b[4] != 6 || b[5] != 4 {
            return false;
        }
        let (op, sender_mac, sender_ip, target_ip) = (get16(b, 6), get_mac(b, 8), get32(b, 14), get32(b, 24));
        if let Some(frame) = self.arp.learn(sender_ip, sender_mac, self.now) {
            let ok = phy.tx(frame); // 之前因为不知道地址而暂存的报文
            self.count_tx(ok);
        }
        if op == 1 && target_ip == self.cfg.ip {
            self.send_arp(phy, 2, sender_mac, sender_ip);
        }
        true
    }

    /// 一个 IP 报文: 来自网卡 (local = false) 或者本机 (local = true)
    pub fn input_ip(&mut self, phy: &mut dyn Phy, b: &[u8], local: bool) -> bool {
        let Some(ip) = parse_ipv4(b) else {
            return false;
        };
        // 来自网线的报文, 来源不可能是本机、127.x.x.x 或者广播地址
        if !local && (self.is_local(ip.src) || is_loopback(ip.dst) || ip.src == BROADCAST_IP) {
            return false;
        }
        if !self.is_local(ip.dst) {
            return false;
        }
        match ip.proto {
            PROTO_ICMP => self.input_icmp(phy, &ip),
            PROTO_UDP => self.input_udp(phy, &ip),
            PROTO_TCP => self.input_tcp(phy, &ip),
            _ => false,
        }
    }

    fn input_icmp(&mut self, phy: &mut dyn Phy, ip: &Ipv4) -> bool {
        let m = ip.payload;
        if m.len() < 8 || checksum(m) != 0 {
            return false;
        }
        match m[0] {
            ICMP_ECHO => {
                // 回显: 内容原样发回, 只改类型和校验和
                let out = &mut self.tx[L4..L4 + m.len()];
                out.copy_from_slice(m);
                out[0] = ICMP_ECHO_REPLY;
                put16(out, 2, 0);
                let c = checksum(out);
                put16(out, 2, c);
                self.send_ip(phy, ip.dst, ip.src, PROTO_ICMP, m.len()).is_ok()
            }
            ICMP_ECHO_REPLY => self.deliver_icmp(phy, get16(m, 4), ip),
            ICMP_UNREACHABLE | ICMP_TIME_EXCEEDED => {
                // 负载是出错报文的 IP 头部和后面至少 8 个字节, 从中找出是哪个套接字发的
                let orig = &m[8..];
                if orig.len() < IP_HLEN {
                    return false;
                }
                let hlen = (orig[0] & 0xf) as usize * 4;
                if hlen < IP_HLEN || orig.len() < hlen + 8 || get32(orig, 12) != ip.dst {
                    return false;
                }
                let inner = &orig[hlen..];
                match orig[9] {
                    PROTO_ICMP => inner[0] == ICMP_ECHO && self.deliver_icmp(phy, get16(inner, 4), ip),
                    PROTO_UDP if m[0] == ICMP_UNREACHABLE => {
                        // UDP 没有连接, 只能在下一次接收时告诉发送者
                        let Some(s) = self.socks.find(Kind::Udp, get16(inner, 0)) else {
                            return false;
                        };
                        self.socks.socks[s].refused = true;
                        phy.wake(s);
                        true
                    }
                    PROTO_TCP if m[0] == ICMP_UNREACHABLE => {
                        self.tcp_unreachable(phy, get32(orig, 16), (get16(inner, 0), get16(inner, 2)))
                    }
                    _ => false,
                }
            }
            _ => false,
        }
    }

    fn input_udp(&mut self, phy: &mut dyn Phy, ip: &Ipv4) -> bool {
        let d = ip.payload;
        if d.len() < UDP_HLEN {
            return false;
        }
        let len = get16(d, 4) as usize;
        if len < UDP_HLEN || len > d.len() {
            return false;
        }
        let d = &d[..len];
        // 校验和为 0 表示发送者没有计算
        if get16(d, 6) != 0 && l4_checksum(ip.src, ip.dst, PROTO_UDP, d) != 0 {
            return false;
        }
        let Some(s) = self.socks.find(Kind::Udp, get16(d, 2)) else {
            self.send_unreachable(phy, ip);
            return false;
        };
        let from = NetAddr { ip: ip.src, port: get16(d, 0), ttl: ip.ttl as u16 };
        let ok = self.socks.push(s, &d[UDP_HLEN..], from);
        if ok {
            phy.wake(s);
        }
        ok
    }

    /// 回答"端口不可到达" (类型 3 代码 3), 引用原报文的 IP 头部和前 8 个字节
    fn send_unreachable(&mut self, phy: &mut dyn Phy, ip: &Ipv4) {
        let h = ip.header.len();
        let out = &mut self.tx[L4..L4 + 8 + h + 8];
        out[..8].fill(0);
        out[0] = ICMP_UNREACHABLE;
        out[1] = 3;
        out[8..8 + h].copy_from_slice(ip.header);
        out[8 + h..].copy_from_slice(&ip.payload[..8]);
        let c = checksum(out);
        put16(out, 2, c);
        let _ = self.send_ip(phy, ip.dst, ip.src, PROTO_ICMP, 16 + h); // 尽力而为
    }

    fn deliver_icmp(&mut self, phy: &mut dyn Phy, id: u16, ip: &Ipv4) -> bool {
        let Some(s) = self.socks.find(Kind::Icmp, id) else {
            return false;
        };
        let from = NetAddr { ip: ip.src, port: 0, ttl: ip.ttl as u16 };
        let ok = self.socks.push(s, ip.payload, from);
        if ok {
            phy.wake(s);
        }
        ok
    }

    /* ---------------- 发送 ---------------- */

    fn count_tx(&mut self, ok: bool) {
        if ok {
            self.stats.tx_frames += 1;
        } else {
            self.stats.tx_dropped += 1;
        }
    }

    fn send_arp(&mut self, phy: &mut dyn Phy, op: u16, target_mac: [u8; 6], target_ip: u32) {
        let mut f = [0u8; 60]; // 以太网的最短帧 (不含校验序列)
        let eth_dst = if op == 1 { BROADCAST_MAC } else { target_mac };
        put_eth(&mut f, eth_dst, self.cfg.mac, ETHERTYPE_ARP);
        let b = &mut f[ETH_HLEN..];
        put16(b, 0, 1);
        put16(b, 2, ETHERTYPE_IP);
        b[4] = 6;
        b[5] = 4;
        put16(b, 6, op);
        b[8..14].copy_from_slice(&self.cfg.mac);
        put32(b, 14, self.cfg.ip);
        if op != 1 {
            b[18..24].copy_from_slice(&target_mac);
        }
        put32(b, 24, target_ip);
        let ok = phy.tx(&f);
        self.count_tx(ok);
    }

    /// 发往 dst 时使用的本机地址
    fn source_for(&self, dst: u32) -> Result<u32, NetErr> {
        if is_loopback(dst) {
            Ok(LOCALHOST)
        } else if self.cfg.up {
            Ok(self.cfg.ip)
        } else {
            Err(NetErr::Unreachable)
        }
    }

    /// 发送 self.tx 中已经写好的 len 字节传输层数据
    /// 返回 Ok(true) 表示交给了网卡或暂存等待 ARP, 不保证送达; Ok(false) 表示队列满了, 已经丢弃
    fn send_ip(&mut self, phy: &mut dyn Phy, src: u32, dst: u32, proto: u8, len: usize) -> Result<bool, NetErr> {
        if len > PKT_MAX {
            return Err(NetErr::TooBig);
        }
        self.ip_id = self.ip_id.wrapping_add(1);
        put_ipv4(&mut self.tx[ETH_HLEN..], src, dst, proto, DEFAULT_TTL, self.ip_id, len);
        let end = L4 + len;

        if self.is_local(dst) {
            let ok = phy.loopback(&self.tx[ETH_HLEN..end]);
            if !ok {
                self.stats.tx_dropped += 1;
            }
            return Ok(ok);
        }
        if !self.cfg.up {
            return Err(NetErr::Unreachable);
        }
        put_eth(&mut self.tx, [0; 6], self.cfg.mac, ETHERTYPE_IP);
        // 同一个子网的直接发, 其他的交给网关
        let hop = if dst & self.cfg.mask == self.cfg.ip & self.cfg.mask { dst } else { self.cfg.gateway };
        let mac = if dst == BROADCAST_IP {
            BROADCAST_MAC
        } else {
            match self.arp.lookup(hop, &self.tx[..end], self.now) {
                Lookup::Found(mac) => mac,
                Lookup::Wait => return Ok(true),
                Lookup::Request => {
                    self.send_arp(phy, 1, [0; 6], hop);
                    return Ok(true);
                }
            }
        };
        self.tx[0..6].copy_from_slice(&mac);
        let ok = phy.tx(&self.tx[..end]);
        self.count_tx(ok);
        Ok(ok)
    }

    /// 时钟滴答 (约 0.1 秒一次)
    pub fn tick(&mut self, phy: &mut dyn Phy) {
        for ip in self.arp.tick(self.now) {
            if ip != 0 {
                self.send_arp(phy, 1, [0; 6], ip);
            }
        }
        self.tcp_tick(phy);
    }

    /* ---------------- 套接字 ---------------- */

    /// 绑定端口, 返回实际使用的端口; port 为 0 时保留创建套接字时选好的临时端口
    pub fn bind(&mut self, s: usize, port: u16) -> Result<usize, NetErr> {
        let ok = match self.socks.socks[s].kind {
            Kind::Udp => true,
            Kind::Tcp => !self.tcp_started(s), // 连接或监听之后端口不能再改
            _ => false,
        };
        if !ok {
            return Err(NetErr::Invalid);
        }
        if port != 0 && !self.socks.bind(s, port) {
            return Err(NetErr::AddrInUse);
        }
        Ok(self.socks.socks[s].port as usize)
    }

    /// 发送一个报文
    /// ICMP 套接字: data 是完整的回显请求, 标识符和校验和由这里填写, 所以收到的应答一定能找到发送者
    pub fn send_to(&mut self, phy: &mut dyn Phy, s: usize, data: &[u8], to: NetAddr) -> Result<usize, NetErr> {
        let sock = self.socks.socks[s];
        match sock.kind {
            Kind::Icmp => {
                if data.len() < 8 || data[0] != ICMP_ECHO || data[1] != 0 {
                    return Err(NetErr::Invalid);
                }
                if data.len() > PKT_MAX {
                    return Err(NetErr::TooBig);
                }
                let src = self.source_for(to.ip)?;
                let out = &mut self.tx[L4..L4 + data.len()];
                out.copy_from_slice(data);
                put16(out, 4, sock.port);
                put16(out, 2, 0);
                let c = checksum(out);
                put16(out, 2, c);
                self.send_ip(phy, src, to.ip, PROTO_ICMP, data.len())?;
                Ok(data.len())
            }
            Kind::Udp => {
                let len = UDP_HLEN + data.len();
                if to.port == 0 {
                    return Err(NetErr::Invalid);
                }
                if len > PKT_MAX {
                    return Err(NetErr::TooBig);
                }
                let src = self.source_for(to.ip)?;
                let out = &mut self.tx[L4..L4 + len];
                put16(out, 0, sock.port);
                put16(out, 2, to.port);
                put16(out, 4, len as u16);
                put16(out, 6, 0);
                out[UDP_HLEN..].copy_from_slice(data);
                // 结果恰好是 0 时写成 0xffff (反码表示中两者相等), 因为 0 表示没有计算
                let c = l4_checksum(src, to.ip, PROTO_UDP, out);
                put16(out, 6, if c == 0 { 0xffff } else { c });
                self.send_ip(phy, src, to.ip, PROTO_UDP, len)?;
                Ok(data.len())
            }
            Kind::Tcp => self.tcp_write(phy, s, data), // 地址在连接时已经确定
            Kind::Free => Err(NetErr::Invalid),
        }
    }

    pub fn close(&mut self, phy: &mut dyn Phy, s: usize) {
        if self.socks.socks[s].kind == Kind::Tcp {
            self.tcp_close(phy, s);
        }
        self.socks.close(s);
    }

    pub fn recv_from(&mut self, phy: &mut dyn Phy, s: usize, buf: &mut [u8], from: &mut NetAddr) -> Result<usize, NetErr> {
        if self.socks.socks[s].kind == Kind::Tcp {
            return self.tcp_read(phy, s, buf, from);
        }
        if let Some(n) = self.socks.pop(s, buf, from) {
            return Ok(n);
        }
        if core::mem::take(&mut self.socks.socks[s].refused) {
            return Err(NetErr::Refused);
        }
        Err(NetErr::Again)
    }
}
