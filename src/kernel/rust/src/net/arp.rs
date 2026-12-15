// 来源: 本项目原创，拓展十五（网络）。GPL v2。
// 参考: RFC 826 (ARP)。

//! ARP 缓存: IP 地址 -> 以太网地址
//!
//! 查不到时发出请求, 并替调用者暂存一个报文, 收到应答后再发出去。
//! 每个地址只暂存最新的一个: IP 本来就允许丢包, 重传由上层负责。

use super::wire::*;

pub const ARP_ENTRIES: usize = 8;
/// 缓存的有效期; 过期后重新请求, 对方换了网卡也能恢复
const VALID_MS: u64 = 60_000;
/// 请求没有应答时的重发间隔与次数
const RETRY_MS: u64 = 1_000;
const MAX_TRIES: u8 = 3;

const FREE: u8 = 0;
const WAITING: u8 = 1; // 已发出请求, 等应答
const VALID: u8 = 2;

pub struct ArpEntry {
    pub ip: u32,
    pub mac: [u8; 6],
    pub state: u8,
    tries: u8,
    /// WAITING: 下一次重发的时刻; VALID: 过期的时刻
    deadline: u64,
    pend_len: usize,
    pend: [u8; FRAME_MAX],
}

pub struct ArpCache {
    pub entries: [ArpEntry; ARP_ENTRIES],
}

pub enum Lookup {
    /// 已知地址, 可以直接发送
    Found([u8; 6]),
    /// 报文已经暂存, 调用者应当广播一个请求
    Request,
    /// 报文已经暂存, 请求刚刚发过
    Wait,
}

impl ArpEntry {
    const fn new() -> Self {
        ArpEntry { ip: 0, mac: [0; 6], state: FREE, tries: 0, deadline: 0, pend_len: 0, pend: [0; FRAME_MAX] }
    }

    fn stash(&mut self, frame: &[u8]) {
        self.pend[..frame.len()].copy_from_slice(frame);
        self.pend_len = frame.len();
    }
}

impl ArpCache {
    pub const fn new() -> Self {
        const E: ArpEntry = ArpEntry::new();
        ArpCache { entries: [E; ARP_ENTRIES] }
    }

    /// 查 ip 对应的以太网地址。没有时暂存 frame (以太网目的地址留空的完整帧)
    pub fn lookup(&mut self, ip: u32, frame: &[u8], now: u64) -> Lookup {
        if let Some(e) = self.entries.iter_mut().find(|e| e.state != FREE && e.ip == ip) {
            if e.state == VALID && now < e.deadline {
                return Lookup::Found(e.mac);
            }
            e.stash(frame);
            if e.state == VALID {
                e.state = WAITING;
                e.tries = 1;
                e.deadline = now + RETRY_MS;
                return Lookup::Request;
            }
            return Lookup::Wait;
        }
        // 用空闲的表项; 没有就替换最早到期的
        let mut best = 0;
        for (i, e) in self.entries.iter().enumerate() {
            if e.state == FREE {
                best = i;
                break;
            }
            if e.deadline < self.entries[best].deadline {
                best = i;
            }
        }
        let e = &mut self.entries[best];
        e.ip = ip;
        e.mac = [0; 6];
        e.state = WAITING;
        e.tries = 1;
        e.deadline = now + RETRY_MS;
        e.stash(frame);
        Lookup::Request
    }

    /// 得知 ip 的地址是 mac。只更新已有的表项: 不接受没有请求过的地址, 免得别人用伪造的应答填满缓存
    /// 有暂存的报文时填好目的地址返回, 由调用者发送
    pub fn learn(&mut self, ip: u32, mac: [u8; 6], now: u64) -> Option<&[u8]> {
        let e = self.entries.iter_mut().find(|e| e.state != FREE && e.ip == ip)?;
        e.mac = mac;
        e.state = VALID;
        e.deadline = now + VALID_MS;
        if e.pend_len == 0 {
            return None;
        }
        let n = e.pend_len;
        e.pend_len = 0;
        e.pend[0..6].copy_from_slice(&mac);
        Some(&e.pend[..n])
    }

    /// 时钟滴答: 到时间还没有应答的, 返回需要重发请求的地址; 次数用完的放弃 (丢弃暂存的报文)
    pub fn tick(&mut self, now: u64) -> [u32; ARP_ENTRIES] {
        let mut again = [0; ARP_ENTRIES];
        for (e, out) in self.entries.iter_mut().zip(again.iter_mut()) {
            if e.state == WAITING && now >= e.deadline {
                if e.tries >= MAX_TRIES {
                    e.state = FREE;
                    e.pend_len = 0;
                } else {
                    e.tries += 1;
                    e.deadline = now + RETRY_MS;
                    *out = e.ip;
                }
            }
        }
        again
    }
}
