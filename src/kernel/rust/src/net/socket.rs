// 来源: 本项目原创，拓展十五（网络）。GPL v2。

//! 套接字表与收到的报文的缓冲区
//!
//! 收到的报文放在所有套接字共用的缓冲池里, 每个套接字用链表按到达顺序串起自己的那些。
//! 每个套接字最多占用 RX_LIMIT 个, 一个不读数据的程序不会让别的套接字收不到报文。

use super::wire::{IP_HLEN, MTU};

pub const N_SOCK: usize = 32;
const N_PKT: usize = 64;
const RX_LIMIT: u8 = 16;
/// 一个报文的数据最多有多少字节 (IP 负载)
pub const PKT_MAX: usize = MTU - IP_HLEN;

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Kind {
    Free = 0,
    Icmp = 1,
    Udp = 2,
    /// 数据和状态在 tcp.rs 的连接里, 这里只有端口
    Tcp = 3,
}

/// 报文的来源 (与 C 的 netaddr_t 布局一致, 整数都是主机字节序)
#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq)]
pub struct NetAddr {
    pub ip: u32,
    pub port: u16,
    pub ttl: u16,
}

// 链表用"下标 + 1"表示, 0 是空: 这样整个结构的初始值全为 0, 放在 .bss 里不占内核文件的空间
struct Pkt {
    next: u8,
    len: u16,
    from: NetAddr,
    data: [u8; PKT_MAX],
}

#[derive(Clone, Copy)]
pub struct Socket {
    pub kind: Kind,
    /// 本地端口; ICMP 套接字用它作为报文的标识符
    pub port: u16,
    /// 对方回答"这个端口没有人接收": 下一次接收时报告一次
    pub refused: bool,
    head: u8,
    tail: u8,
    count: u8,
}

pub struct SocketTable {
    pub socks: [Socket; N_SOCK],
    pkts: [Pkt; N_PKT],
    free: u8, // 空闲缓冲区的链表
    next_port: u16,
}

impl SocketTable {
    pub const fn new() -> Self {
        const S: Socket = Socket { kind: Kind::Free, port: 0, refused: false, head: 0, tail: 0, count: 0 };
        const P: Pkt = Pkt { next: 0, len: 0, from: NetAddr { ip: 0, port: 0, ttl: 0 }, data: [0; PKT_MAX] };
        SocketTable { socks: [S; N_SOCK], pkts: [P; N_PKT], free: 0, next_port: 0 }
    }

    /// 启动时调用一次: 把全部缓冲区串成空闲链表
    pub fn init(&mut self) {
        for i in 0..N_PKT {
            self.pkts[i].next = if i + 1 < N_PKT { i as u8 + 2 } else { 0 };
        }
        self.free = 1;
        self.next_port = 49152;
    }

    /// 选一个同类套接字没有用过的临时端口 (49152 ~ 65535)
    fn pick_port(&mut self, kind: Kind) -> u16 {
        loop {
            let p = self.next_port;
            self.next_port = if p == u16::MAX { 49152 } else { p + 1 };
            if !self.socks.iter().any(|s| s.kind == kind && s.port == p) {
                return p; // 套接字只有 N_SOCK 个, 一定能找到
            }
        }
    }

    pub fn open(&mut self, kind: Kind) -> Option<usize> {
        let i = self.socks.iter().position(|s| s.kind == Kind::Free)?;
        let port = self.pick_port(kind);
        self.socks[i] = Socket { kind, port, refused: false, head: 0, tail: 0, count: 0 };
        Some(i)
    }

    /// 换成指定的端口; 已经有同类套接字在用时返回 false
    pub fn bind(&mut self, i: usize, port: u16) -> bool {
        let kind = self.socks[i].kind;
        if self.find(kind, port).is_some_and(|j| j != i) {
            return false;
        }
        self.socks[i].port = port;
        true
    }

    pub fn close(&mut self, i: usize) {
        while self.pop(i, &mut [], &mut NetAddr::default()).is_some() {}
        self.socks[i].kind = Kind::Free;
    }

    pub fn find(&self, kind: Kind, port: u16) -> Option<usize> {
        self.socks.iter().position(|s| s.kind == kind && s.port == port)
    }

    /// 把报文放到套接字 i 的队尾; 缓冲区不够时丢弃, 返回 false
    pub fn push(&mut self, i: usize, data: &[u8], from: NetAddr) -> bool {
        if self.socks[i].count >= RX_LIMIT || self.free == 0 || data.len() > PKT_MAX {
            return false;
        }
        let id = self.free;
        let p = &mut self.pkts[id as usize - 1];
        self.free = p.next;
        p.next = 0;
        p.len = data.len() as u16;
        p.from = from;
        p.data[..data.len()].copy_from_slice(data);
        let s = &mut self.socks[i];
        if s.tail == 0 {
            s.head = id;
        } else {
            self.pkts[s.tail as usize - 1].next = id;
        }
        s.tail = id;
        s.count += 1;
        true
    }

    /// 取出队首的报文, 返回拷贝的字节数 (buf 放不下的部分丢弃); 队列为空返回 None
    pub fn pop(&mut self, i: usize, buf: &mut [u8], from: &mut NetAddr) -> Option<usize> {
        let s = &mut self.socks[i];
        if s.head == 0 {
            return None;
        }
        let id = s.head;
        let p = &mut self.pkts[id as usize - 1];
        s.head = p.next;
        if s.head == 0 {
            s.tail = 0;
        }
        s.count -= 1;
        let n = buf.len().min(p.len as usize);
        buf[..n].copy_from_slice(&p.data[..n]);
        *from = p.from;
        p.next = self.free;
        self.free = id;
        Some(n)
    }
}
