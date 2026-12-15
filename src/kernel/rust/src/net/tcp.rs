// 来源: 本项目原创，拓展十五（网络）。GPL v2。
// 参考: RFC 9293 (TCP)、RFC 6298 (重传超时)、RFC 5961 (防止伪造的 RST 与 SYN)、RFC 6582 (快速重传)、RFC 1122 (糊涂窗口)。

//! TCP: 连接管理、滑动窗口、超时重传
//!
//! 一个连接 (`Conn`) 与使用它的套接字是分开的: 程序关闭套接字以后, 连接还要把缓冲区里的数据和
//! FIN 发完, 再经过 TIME_WAIT 才消失; 反过来, 监听套接字收到的新连接在 accept 之前还没有套接字。
//!
//! 每个连接有两个环形缓冲区。发送缓冲区从 `snd_una` (最早的未确认字节) 开始, 确认到达才释放,
//! 重传就是把 `snd_nxt` 退回 `snd_una` 再发一遍。只接收按顺序到达的数据: 提前到达的段丢弃并重复确认,
//! 由对方重传, 这样不需要保存乱序数据。
//!
//! 没有实现: 拥塞控制、窗口缩放、选择确认、时间戳。

use super::socket::{Kind, NetAddr, N_SOCK};
use super::wire::*;
use super::socket::PKT_MAX;
use super::{NetErr, Phy, Stack, L4};

/// 连接总数 (包括监听的、等待 accept 的和 TIME_WAIT 的)
pub const N_CONN: usize = if cfg!(test) { 8 } else { 32 };
pub const SND_BUF: usize = 8 * 1024;
pub const RCV_BUF: usize = 16 * 1024;
const TCP_HLEN: usize = 20;
/// 一段最多携带的数据
pub const MSS: usize = PKT_MAX - TCP_HLEN;
/// 对方没有说明时的 MSS (RFC 9293 3.7.1)
const DEFAULT_MSS: u16 = 536;

// 时间都以毫秒计; 定时器由 0.1 秒一次的时钟滴答驱动
const RTO_INIT: u32 = 1000;
const RTO_MIN: u32 = 200;
const RTO_MAX: u32 = 10_000;
const SYN_TRIES: u8 = 5;
const MAX_TRIES: u8 = 8;
/// 主动关闭的一方等待迟到的报文消失 (RFC 建议 4 分钟, 这里连接总数很少, 缩短)
const TIME_WAIT_MS: u64 = 5_000;
/// 套接字已经关闭、等待对方发 FIN 的最长时间
const FIN_WAIT_MS: u64 = 10_000;

/// 对可疑的段 (序号不对、伪造的 RST) 最多多久回答一次
const CHALLENGE_MS: u64 = 500;

const FIN: u8 = 1;
const SYN: u8 = 2;
const RST: u8 = 4;
const PSH: u8 = 8;
const ACK: u8 = 16;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(u8)]
pub enum State {
    /// 空闲; 或者已经中断、套接字还没有关闭 (owner 不为 0, err 是原因)
    Closed = 0,
    Listen,
    SynSent,
    SynRcvd,
    Established,
    FinWait1,
    FinWait2,
    CloseWait,
    Closing,
    LastAck,
    TimeWait,
}
use State::*;

#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum Reason {
    None = 0,
    Refused,
    Reset,
    Timeout,
}

// 全部字段的初始值都是 0, 整个表放在 .bss 里
pub struct Conn {
    pub state: State,
    owner: u8,  // 套接字编号 + 1; 0 表示没有 (还没有 accept, 或者已经关闭)
    parent: u8, // 等待 accept 的连接: 监听它的连接编号 + 1
    backlog: u8,
    err: Reason,
    tries: u8, // 连续超时的次数
    dup_acks: u8,
    local_ip: u32,
    remote_ip: u32,
    local_port: u16,
    remote_port: u16,
    peer_mss: u16,

    snd_una: u32,
    snd_nxt: u32,
    snd_max: u32, // 发送过的最高序号 (重传时 snd_nxt 会退回)
    recover: u32, // 上次重传时的 snd_max: 确认到达它之前不再快速重传
    snd_wnd: u32,
    snd_wl1: u32, // 上次更新窗口的段的序号与确认号, 防止旧的段把窗口改回去
    snd_wl2: u32,
    rcv_nxt: u32,
    rcv_adv: u32, // 已经告诉对方的窗口右边界

    rto: u32,
    srtt8: u32, // 平滑往返时间的 8 倍
    rttvar4: u32,
    rtt_seq: u32, // 正在计时的段; rtt_start 为 0 表示没有
    rtt_start: u64,
    challenged: u64, // 上次回答可疑的段的时刻
    timer: u64, // 重传、探测或 TIME_WAIT 的到期时刻, 0 表示没有

    s_head: u16,
    s_len: u16,
    r_head: u16,
    r_len: u16,
    sbuf: [u8; SND_BUF],
    rbuf: [u8; RCV_BUF],
}

pub struct Tcp {
    pub conns: [Conn; N_CONN],
    secret: u32,
}

/// a 在 b 之后 (序号会回绕, 所以比较差值的符号)
fn after(a: u32, b: u32) -> bool {
    (a.wrapping_sub(b) as i32) > 0
}

/// 从环形缓冲区的 off 处读出 out.len() 个字节
fn ring_read(buf: &[u8], head: u16, off: usize, out: &mut [u8]) {
    let i = (head as usize + off) % buf.len();
    let first = out.len().min(buf.len() - i);
    let rest = out.len() - first;
    out[..first].copy_from_slice(&buf[i..i + first]);
    out[first..].copy_from_slice(&buf[..rest]);
}

fn ring_write(buf: &mut [u8], head: u16, off: usize, data: &[u8]) {
    let i = (head as usize + off) % buf.len();
    let first = data.len().min(buf.len() - i);
    buf[i..i + first].copy_from_slice(&data[..first]);
    buf[..data.len() - first].copy_from_slice(&data[first..]);
}

/// 已经检查过的 TCP 段
struct Seg<'a> {
    src_port: u16,
    dst_port: u16,
    seq: u32,
    ack: u32,
    flags: u8,
    wnd: u32,
    mss: Option<u16>,
    data: &'a [u8],
}

impl Seg<'_> {
    fn has(&self, f: u8) -> bool {
        self.flags & f != 0
    }
    /// 占用的序号个数 (SYN 和 FIN 各占一个)
    fn len(&self) -> u32 {
        self.data.len() as u32 + self.has(SYN) as u32 + self.has(FIN) as u32
    }
}

fn parse<'a>(ip: &Ipv4<'a>) -> Option<Seg<'a>> {
    let b = ip.payload;
    if b.len() < TCP_HLEN || l4_checksum(ip.src, ip.dst, PROTO_TCP, b) != 0 {
        return None;
    }
    let hlen = (b[12] >> 4) as usize * 4;
    if hlen < TCP_HLEN || hlen > b.len() {
        return None;
    }
    // 选项: 只认识 MSS
    let mut mss = None;
    let mut o = &b[TCP_HLEN..hlen];
    while let [kind, rest @ ..] = o {
        match kind {
            0 => break,
            1 => o = rest,
            _ => {
                let n = *rest.first()? as usize;
                if n < 2 || n > o.len() {
                    return None;
                }
                if *kind == 2 && n == 4 {
                    mss = Some(get16(o, 2));
                }
                o = &o[n..];
            }
        }
    }
    Some(Seg {
        src_port: get16(b, 0),
        dst_port: get16(b, 2),
        seq: get32(b, 4),
        ack: get32(b, 8),
        flags: b[13],
        wnd: get16(b, 14) as u32,
        mss,
        data: &b[hlen..],
    })
}

impl Conn {
    const NEW: Conn = Conn {
        state: Closed,
        owner: 0,
        parent: 0,
        backlog: 0,
        err: Reason::None,
        tries: 0,
        dup_acks: 0,
        local_ip: 0,
        remote_ip: 0,
        local_port: 0,
        remote_port: 0,
        peer_mss: 0,
        snd_una: 0,
        snd_nxt: 0,
        snd_max: 0,
        recover: 0,
        snd_wnd: 0,
        snd_wl1: 0,
        snd_wl2: 0,
        rcv_nxt: 0,
        rcv_adv: 0,
        rto: 0,
        srtt8: 0,
        rttvar4: 0,
        rtt_seq: 0,
        rtt_start: 0,
        challenged: 0,
        timer: 0,
        s_head: 0,
        s_len: 0,
        r_head: 0,
        r_len: 0,
        sbuf: [0; SND_BUF],
        rbuf: [0; RCV_BUF],
    };

    /// 除缓冲区内容外恢复初始值
    fn reset(&mut self) {
        // 缓冲区有 24KB, 逐个字段赋值, 避免在内核栈上构造整个结构
        self.state = Closed;
        self.owner = 0;
        self.parent = 0;
        self.backlog = 0;
        self.err = Reason::None;
        self.tries = 0;
        self.dup_acks = 0;
        self.local_ip = 0;
        self.remote_ip = 0;
        self.local_port = 0;
        self.remote_port = 0;
        self.peer_mss = DEFAULT_MSS;
        self.snd_wnd = 0;
        self.rto = RTO_INIT;
        self.srtt8 = 0;
        self.rttvar4 = 0;
        self.rtt_start = 0;
        self.challenged = 0;
        self.timer = 0;
        self.s_head = 0;
        self.s_len = 0;
        self.r_head = 0;
        self.r_len = 0;
    }

    fn is_free(&self) -> bool {
        self.state == Closed && self.owner == 0
    }

    fn rcv_space(&self) -> u32 {
        (RCV_BUF - self.r_len as usize) as u32
    }

    fn synchronized(&self) -> bool {
        self.state as u8 >= Established as u8
    }

    /// 新的往返时间样本 (RFC 6298)
    fn rtt_sample(&mut self, ms: u32) {
        let ms = ms.max(1);
        if self.srtt8 == 0 {
            self.srtt8 = ms * 8;
            self.rttvar4 = ms * 2;
        } else {
            let diff = (self.srtt8 / 8).abs_diff(ms);
            self.rttvar4 = self.rttvar4 - self.rttvar4 / 4 + diff;
            self.srtt8 = self.srtt8 - self.srtt8 / 8 + ms;
        }
        self.rto = (self.srtt8 / 8 + self.rttvar4.max(100)).clamp(RTO_MIN, RTO_MAX);
    }

    /// 收到确认: 释放发送缓冲区。返回 FIN 是否也被确认了
    fn acked(&mut self, ack: u32, now: u64) -> bool {
        let n = ack.wrapping_sub(self.snd_una) as usize;
        let data = n.min(self.s_len as usize);
        self.s_head = ((self.s_head as usize + data) % SND_BUF) as u16;
        self.s_len -= data as u16;
        self.snd_una = ack;
        if after(ack, self.snd_nxt) {
            self.snd_nxt = ack; // 超时之后退回过, 而原来发的其实到了
        }
        if self.rtt_start != 0 && after(ack, self.rtt_seq) {
            self.rtt_sample(now.saturating_sub(self.rtt_start) as u32);
            self.rtt_start = 0;
        }
        self.tries = 0;
        self.dup_acks = 0;
        self.timer = if ack == self.snd_max { 0 } else { now + self.rto as u64 };
        n > data
    }
}

impl Tcp {
    pub const fn new() -> Self {
        Tcp { conns: [Conn::NEW; N_CONN], secret: 0 }
    }

    fn of(&self, sock: usize) -> Option<usize> {
        self.conns.iter().position(|c| c.owner as usize == sock + 1)
    }

    fn alloc(&mut self) -> Option<usize> {
        let free = self.conns.iter().position(|c| c.is_free());
        // 没有空闲的: 提前结束最早的一个 TIME_WAIT
        let i = free.or_else(|| {
            let waiting = self.conns.iter().enumerate().filter(|(_, c)| c.state == TimeWait && c.owner == 0);
            waiting.min_by_key(|(_, c)| c.timer).map(|(i, _)| i)
        })?;
        self.conns[i].reset();
        Some(i)
    }

    /// 初始序号: 随时间增长 (约每 4 微秒加 1), 再加上与地址有关的偏移, 不同连接之间不容易猜到
    /// 这里的混合函数不是密码学意义上的哈希
    fn initial_seq(&mut self, c: usize, now: u64) -> u32 {
        let k = &self.conns[c];
        let mut h = self.secret ^ k.remote_ip;
        for v in [k.local_ip, (k.local_port as u32) << 16 | k.remote_port as u32, self.secret] {
            h = (h ^ v).wrapping_mul(0x9e37_79b1);
            h ^= h >> 15;
        }
        h.wrapping_add((now as u32).wrapping_mul(250))
    }

    fn is_child(&self, c: usize, listener: usize) -> bool {
        let k = &self.conns[c];
        k.parent as usize == listener + 1 && k.state != Closed
    }
}

impl Stack {
    /// 随机数种子 (启动时设置一次)
    pub fn tcp_seed(&mut self, seed: u32) {
        self.tcp.secret = seed;
    }

    /* ---------------- 发送 ---------------- */

    /// 组装并发送一段; data = (在发送缓冲区中的偏移, 长度)。网卡忙时返回 false
    fn tcp_send(&mut self, phy: &mut dyn Phy, c: usize, flags: u8, seq: u32, data: (usize, usize)) -> bool {
        let k = &mut self.tcp.conns[c];
        let hlen = if flags & SYN != 0 { TCP_HLEN + 4 } else { TCP_HLEN };
        let len = hlen + data.1;
        // 窗口的右边界一次至少前进一个 MSS, 否则保持不动: 避免对方发很小的段 (糊涂窗口)
        // (收下窗口关闭时的探测字节之后, rcv_nxt 会超过原来的右边界)
        let told = if after(k.rcv_adv, k.rcv_nxt) { k.rcv_adv.wrapping_sub(k.rcv_nxt) } else { 0 };
        let space = k.rcv_space();
        let wnd = if space >= told + MSS as u32 { space } else { told };
        let b = &mut self.tx[L4..L4 + len];
        put16(b, 0, k.local_port);
        put16(b, 2, k.remote_port);
        put32(b, 4, seq);
        put32(b, 8, if flags & ACK != 0 { k.rcv_nxt } else { 0 });
        b[12] = (hlen as u8 / 4) << 4;
        b[13] = flags;
        put16(b, 14, wnd as u16);
        put32(b, 16, 0); // 校验和、紧急指针
        if flags & SYN != 0 {
            b[20] = 2;
            b[21] = 4;
            put16(b, 22, MSS as u16);
        }
        ring_read(&k.sbuf, k.s_head, data.0, &mut b[hlen..]);
        k.rcv_adv = k.rcv_nxt.wrapping_add(wnd);
        let (src, dst) = (k.local_ip, k.remote_ip);
        let sum = l4_checksum(src, dst, PROTO_TCP, b);
        put16(b, 16, sum);
        self.send_ip(phy, src, dst, PROTO_TCP, len) == Ok(true)
    }

    /// 对不属于任何连接的段回答 RST
    fn tcp_reject(&mut self, phy: &mut dyn Phy, ip: &Ipv4, s: &Seg) {
        if s.has(RST) {
            return;
        }
        let b = &mut self.tx[L4..L4 + TCP_HLEN];
        b.fill(0);
        put16(b, 0, s.dst_port);
        put16(b, 2, s.src_port);
        if s.has(ACK) {
            put32(b, 4, s.ack);
            b[13] = RST;
        } else {
            put32(b, 8, s.seq.wrapping_add(s.len()));
            b[13] = RST | ACK;
        }
        b[12] = 5 << 4;
        let sum = l4_checksum(ip.dst, ip.src, PROTO_TCP, b);
        put16(b, 16, sum);
        let _ = self.send_ip(phy, ip.dst, ip.src, PROTO_TCP, TCP_HLEN); // 尽力而为
    }

    fn tcp_ack(&mut self, phy: &mut dyn Phy, c: usize) {
        let seq = self.tcp.conns[c].snd_nxt;
        self.tcp_send(phy, c, ACK, seq, (0, 0));
    }

    /// 收到不带数据的可疑的段: 用一个确认告诉对方现在的序号。必须限制频率 (RFC 5961 第 7 节):
    /// 双方的序号一旦对不上, 每个确认都会引出对方的另一个确认, 没有尽头
    fn tcp_challenge(&mut self, phy: &mut dyn Phy, c: usize) {
        let now = self.now;
        let k = &mut self.tcp.conns[c];
        if k.challenged == 0 || now >= k.challenged + CHALLENGE_MS {
            k.challenged = now.max(1);
            self.tcp_ack(phy, c);
        }
    }

    /// 发出窗口允许的全部数据和 FIN; must_ack: 即使没有可发的也要发一个确认
    /// probe: 对方窗口为 0 时仍然发 1 个字节, 促使对方重新报告窗口
    fn tcp_output(&mut self, phy: &mut dyn Phy, c: usize, mut must_ack: bool, probe: bool) {
        loop {
            let now = self.now;
            let k = &mut self.tcp.conns[c];
            if k.state == SynSent || k.state == SynRcvd {
                if k.snd_nxt == k.snd_una || must_ack {
                    let (flags, iss) = (if k.state == SynSent { SYN } else { SYN | ACK }, k.snd_una);
                    k.snd_nxt = iss.wrapping_add(1);
                    k.snd_max = k.snd_nxt;
                    k.timer = now + k.rto as u64;
                    if k.tries == 0 {
                        k.rtt_seq = iss;
                        k.rtt_start = now;
                    }
                    self.tcp_send(phy, c, flags, iss, (0, 0));
                }
                return;
            }
            if !k.synchronized() {
                return;
            }
            let off = k.snd_nxt.wrapping_sub(k.snd_una) as usize; // 已经发出的 (FIN 发出之后会是 s_len + 1)
            let avail = (k.s_len as usize).saturating_sub(off);
            let wnd = (k.snd_wnd as usize).max(probe as usize);
            let n = avail.min(wnd.saturating_sub(off)).min(k.peer_mss as usize).min(MSS);
            // 这三个状态表示程序不再发送, 而 FIN 还没有被确认: 跟在最后一个字节后面发出
            let closing = matches!(k.state, FinWait1 | Closing | LastAck);
            let fin = closing && off + n == k.s_len as usize;
            if n == 0 && !fin {
                // 窗口关闭, 又没有在途的数据可以等: 用定时器探测
                if avail > 0 && off == 0 && k.timer == 0 {
                    k.timer = now + k.rto as u64;
                }
                if must_ack {
                    self.tcp_ack(phy, c);
                }
                return;
            }
            let seq = k.snd_nxt;
            let end = seq.wrapping_add(n as u32 + fin as u32);
            let fresh = !after(k.snd_max, seq);
            let mut flags = ACK;
            if n == avail {
                flags |= PSH;
            }
            if fin {
                flags |= FIN;
            }
            if k.timer == 0 {
                k.timer = now + k.rto as u64;
            }
            if !self.tcp_send(phy, c, flags, seq, (off, n)) {
                return; // 网卡的发送队列满了: 确认到达或者定时器到期时再继续
            }
            let k = &mut self.tcp.conns[c];
            if after(end, k.snd_max) {
                k.snd_max = end;
            }
            if fresh && k.rtt_start == 0 {
                k.rtt_seq = seq; // 只给没有重传过的数据计时 (Karn 算法)
                k.rtt_start = now;
            }
            must_ack = false;
            if probe {
                return; // snd_nxt 不前进: 窗口打开后从这个字节重新发
            }
            k.snd_nxt = end;
        }
    }

    /* ---------------- 接收 ---------------- */

    fn tcp_wake(&mut self, phy: &mut dyn Phy, c: usize) {
        let k = &self.tcp.conns[c];
        if k.owner != 0 {
            phy.wake(k.owner as usize - 1);
        } else if k.parent != 0 {
            let l = self.tcp.conns[k.parent as usize - 1].owner;
            phy.wake(l as usize - 1);
        }
    }

    /// 连接中断: 有套接字时记下原因, 等程序关闭它; 没有就立刻释放
    fn tcp_abort(&mut self, phy: &mut dyn Phy, c: usize, why: Reason) {
        let k = &mut self.tcp.conns[c];
        k.state = Closed;
        k.err = why;
        k.timer = 0;
        k.s_len = 0;
        k.parent = 0;
        self.tcp_wake(phy, c);
    }

    fn tcp_time_wait(&mut self, c: usize) {
        let k = &mut self.tcp.conns[c];
        k.state = TimeWait;
        k.timer = self.now + TIME_WAIT_MS;
    }

    pub(super) fn input_tcp(&mut self, phy: &mut dyn Phy, ip: &Ipv4) -> bool {
        let Some(s) = parse(ip) else {
            return false;
        };
        let mut found = self.tcp.conns.iter().position(|k| {
            k.state != Closed
                && k.state != Listen
                && (k.local_port, k.remote_port) == (s.dst_port, s.src_port)
                && (k.local_ip, k.remote_ip) == (ip.dst, ip.src)
        });
        // 对方用同一个端口重新连接: 序号更新就让出 TIME_WAIT 的连接
        if let Some(c) = found {
            let k = &mut self.tcp.conns[c];
            if k.state == TimeWait && k.owner == 0 && s.flags & (SYN | ACK | RST) == SYN && after(s.seq, k.rcv_nxt) {
                k.reset();
                found = None;
            }
        }
        match found {
            Some(c) if self.tcp.conns[c].state == SynSent => self.tcp_in_syn_sent(phy, c, ip, &s),
            Some(c) => self.tcp_in(phy, c, ip, &s),
            None => {
                let l = self.tcp.conns.iter().position(|k| k.state == Listen && k.local_port == s.dst_port);
                let Some(l) = l else {
                    self.tcp_reject(phy, ip, &s);
                    return false;
                };
                self.tcp_in_listen(phy, l, ip, &s)
            }
        }
    }

    fn tcp_in_listen(&mut self, phy: &mut dyn Phy, l: usize, ip: &Ipv4, s: &Seg) -> bool {
        if s.has(RST) {
            return false;
        }
        if s.has(ACK) || !s.has(SYN) {
            self.tcp_reject(phy, ip, s);
            return false;
        }
        // 等待 accept 的太多, 或者没有空闲的连接: 不回答, 对方会重发 SYN
        let waiting = (0..N_CONN).filter(|&i| self.tcp.is_child(i, l)).count();
        if waiting >= self.tcp.conns[l].backlog as usize {
            return false;
        }
        let Some(c) = self.tcp.alloc() else {
            return false;
        };
        let k = &mut self.tcp.conns[c];
        k.state = SynRcvd;
        k.parent = l as u8 + 1;
        k.local_ip = ip.dst;
        k.remote_ip = ip.src;
        k.local_port = s.dst_port;
        k.remote_port = s.src_port;
        k.rcv_nxt = s.seq.wrapping_add(1);
        k.rcv_adv = k.rcv_nxt;
        self.tcp_start(c, s);
        self.tcp_output(phy, c, false, false);
        true
    }

    /// 选定初始序号; 从对方的 SYN 中取出窗口和 MSS
    fn tcp_start(&mut self, c: usize, s: &Seg) {
        let iss = self.tcp.initial_seq(c, self.now);
        let k = &mut self.tcp.conns[c];
        k.snd_una = iss;
        k.snd_nxt = iss;
        k.snd_max = iss;
        k.recover = iss;
        k.tcp_peer(s);
    }

    fn tcp_in_syn_sent(&mut self, phy: &mut dyn Phy, c: usize, ip: &Ipv4, s: &Seg) -> bool {
        let k = &mut self.tcp.conns[c];
        if s.has(ACK) && s.ack != k.snd_max {
            self.tcp_reject(phy, ip, s);
            return false;
        }
        if s.has(RST) {
            if s.has(ACK) {
                self.tcp_abort(phy, c, Reason::Refused);
            }
            return s.has(ACK);
        }
        if !s.has(SYN) {
            return false;
        }
        k.rcv_nxt = s.seq.wrapping_add(1);
        k.rcv_adv = k.rcv_nxt;
        k.tcp_peer(s);
        if s.has(ACK) {
            k.acked(s.ack, self.now);
            k.state = Established;
            self.tcp_wake(phy, c);
            self.tcp_output(phy, c, true, false);
        } else {
            k.state = SynRcvd; // 双方同时发起连接
            self.tcp_output(phy, c, true, false);
        }
        true
    }

    /// 除 LISTEN、SYN_SENT 之外各状态的处理, 次序依照 RFC 9293 3.10.7.4
    fn tcp_in(&mut self, phy: &mut dyn Phy, c: usize, ip: &Ipv4, s: &Seg) -> bool {
        let now = self.now;
        let k = &mut self.tcp.conns[c];

        // 1. 序号是否在接收窗口内
        let (wnd, len) = (k.rcv_space(), s.len());
        let in_wnd = |q: u32| q.wrapping_sub(k.rcv_nxt) < wnd;
        let ok = match (len, wnd) {
            (0, 0) => s.seq == k.rcv_nxt,
            (0, _) => in_wnd(s.seq),
            (_, 0) => false,
            _ => in_wnd(s.seq) || in_wnd(s.seq.wrapping_add(len - 1)),
        };
        if !ok {
            if s.has(RST) {
                return false;
            }
            if k.state == TimeWait {
                k.timer = now + TIME_WAIT_MS; // 对方没有收到最后的确认, 重发了 FIN
            }
            // 窗口关闭时对方的探测: 数据不能要, 其中的确认号仍然有效
            if !(wnd == 0 && s.seq == k.rcv_nxt && s.has(ACK)) || s.has(SYN) {
                if len == 0 || s.has(SYN) {
                    self.tcp_challenge(phy, c);
                } else {
                    self.tcp_ack(phy, c); // 重复的数据: 对方没有收到之前的确认
                }
                return false;
            }
        }

        // 2. RST: 序号必须恰好是下一个, 否则可能是伪造的, 只回一个确认 (RFC 5961)
        if s.has(RST) {
            if s.seq != k.rcv_nxt {
                self.tcp_challenge(phy, c);
                return false;
            }
            let why = if k.state == SynRcvd { Reason::Refused } else { Reason::Reset };
            if k.state == TimeWait || k.state == LastAck || k.state == Closing {
                k.state = Closed; // 双方都已经关闭, 没有人在等结果
                k.timer = 0;
                k.s_len = 0;
            } else {
                self.tcp_abort(phy, c, why);
            }
            return true;
        }
        if s.has(SYN) {
            self.tcp_challenge(phy, c);
            return false;
        }
        if !s.has(ACK) {
            return false;
        }

        // 3. 确认号
        if k.state == SynRcvd {
            if s.ack != k.snd_max {
                self.tcp_reject(phy, ip, s);
                return false;
            }
            k.acked(s.ack, now);
            k.state = Established;
            k.snd_wnd = s.wnd;
            k.snd_wl1 = s.seq;
            k.snd_wl2 = s.ack;
            self.tcp_wake(phy, c);
        }
        let k = &mut self.tcp.conns[c];
        if after(s.ack, k.snd_max) {
            self.tcp_challenge(phy, c); // 确认了还没有发送的数据
            return false;
        }
        let mut resend = false;
        let old_wnd = k.snd_wnd;
        if after(s.ack, k.snd_una) {
            let fin_acked = k.acked(s.ack, now);
            if fin_acked {
                match k.state {
                    FinWait1 => {
                        k.state = FinWait2;
                        k.timer = if k.owner == 0 { now + FIN_WAIT_MS } else { 0 };
                    }
                    Closing => self.tcp_time_wait(c),
                    LastAck => {
                        k.state = Closed;
                        k.timer = 0;
                        return true;
                    }
                    _ => {}
                }
            }
            self.tcp_wake(phy, c);
        } else if s.ack == k.snd_una {
            if k.snd_wnd == 0 && k.owner != 0 {
                // 对方还在, 只是窗口没有打开: 一直探测下去
                // 程序已经关闭的连接除外, 否则对方一直不读就能永远占住它
                k.tries = 0;
            }
            if len == 0 && s.wnd == k.snd_wnd && k.snd_max != k.snd_una && k.snd_wnd != 0 {
                // 连续 3 个重复的确认: 有一段丢了而后面的到了, 不必等超时
                // 重发的段也会引出重复的确认, 所以同一批数据只这样重发一次 (RFC 6582)
                k.dup_acks = k.dup_acks.saturating_add(1);
                resend = k.dup_acks == 3 && !after(k.recover, k.snd_una);
            }
        }
        let k = &mut self.tcp.conns[c];
        if after(s.seq, k.snd_wl1) || (s.seq == k.snd_wl1 && !after(k.snd_wl2, s.ack)) {
            k.snd_wnd = s.wnd;
            k.snd_wl1 = s.seq;
            k.snd_wl2 = s.ack;
            if old_wnd == 0 && s.wnd > 0 && (k.s_len > 0 || k.snd_una != k.snd_max) {
                k.timer = 0; // 探测结束, 重新按重传计时
                k.snd_nxt = k.snd_una;
            }
        }
        if resend {
            k.snd_nxt = k.snd_una;
            k.recover = k.snd_max;
            k.rtt_start = 0;
        }

        // 4. 数据: 只要恰好接上的部分
        // 不带数据的段从不回答: 否则两个方向都丢了数据时, 双方会不停地互相确认
        let must_ack = len > 0;
        let skip = k.rcv_nxt.wrapping_sub(s.seq) as usize;
        if len > 0 && skip <= s.data.len() && matches!(k.state, Established | FinWait1 | FinWait2) {
            let data = &s.data[skip..];
            if k.owner == 0 && k.parent == 0 && !data.is_empty() {
                // 程序已经关闭套接字, 这些数据不会有人读: 告诉对方
                let seq = k.snd_nxt;
                self.tcp_send(phy, c, RST | ACK, seq, (0, 0));
                self.tcp_abort(phy, c, Reason::Reset);
                return false;
            }
            let n = data.len().min(wnd as usize);
            ring_write(&mut k.rbuf, k.r_head, k.r_len as usize, &data[..n]);
            k.r_len += n as u16;
            k.rcv_nxt = k.rcv_nxt.wrapping_add(n as u32);
            let mut news = n > 0;

            // 5. FIN
            if s.has(FIN) && n == data.len() {
                k.rcv_nxt = k.rcv_nxt.wrapping_add(1);
                news = true;
                match k.state {
                    Established => k.state = CloseWait,
                    FinWait1 => k.state = Closing,
                    _ => self.tcp_time_wait(c),
                }
            }
            if news {
                self.tcp_wake(phy, c);
            }
        }
        self.tcp_output(phy, c, must_ack, false);
        true
    }

    /// ICMP 报告对方不可到达: 只影响正在建立的连接
    pub(super) fn tcp_unreachable(&mut self, phy: &mut dyn Phy, remote: u32, ports: (u16, u16)) -> bool {
        let c = self.tcp.conns.iter().position(|k| {
            k.state == SynSent && k.remote_ip == remote && (k.local_port, k.remote_port) == ports
        });
        if let Some(c) = c {
            self.tcp_abort(phy, c, Reason::Refused);
        }
        c.is_some()
    }

    /* ---------------- 定时器 ---------------- */

    pub(super) fn tcp_tick(&mut self, phy: &mut dyn Phy) {
        for c in 0..N_CONN {
            let now = self.now;
            let k = &mut self.tcp.conns[c];
            if k.timer == 0 || now < k.timer {
                continue;
            }
            k.timer = 0;
            if k.state == TimeWait || k.state == FinWait2 {
                k.state = Closed;
                continue;
            }
            k.tries += 1;
            let limit = if k.synchronized() { MAX_TRIES } else { SYN_TRIES };
            if k.tries > limit {
                self.tcp_abort(phy, c, Reason::Timeout);
                continue;
            }
            k.rto = (k.rto * 2).min(RTO_MAX);
            k.rtt_start = 0;
            k.dup_acks = 0;
            k.recover = k.snd_max;
            k.snd_nxt = k.snd_una; // 从最早的未确认字节开始重发
            let probe = k.snd_wnd == 0 && k.synchronized();
            self.tcp_output(phy, c, false, probe);
        }
    }

    /* ---------------- 套接字操作 ---------------- */

    fn tcp_error(&self, c: usize) -> NetErr {
        match self.tcp.conns[c].err {
            Reason::None => NetErr::Invalid,
            Reason::Refused => NetErr::Refused,
            Reason::Reset => NetErr::Reset,
            Reason::Timeout => NetErr::TimedOut,
        }
    }

    pub(super) fn tcp_started(&self, sock: usize) -> bool {
        self.tcp.of(sock).is_some()
    }

    /// 开始接受连接; 最多 backlog 个连接等待 accept
    pub fn tcp_listen(&mut self, sock: usize, backlog: usize) -> Result<usize, NetErr> {
        if self.socks.socks[sock].kind != Kind::Tcp || self.tcp.of(sock).is_some() {
            return Err(NetErr::Invalid);
        }
        let c = self.tcp.alloc().ok_or(NetErr::NoSpace)?;
        let k = &mut self.tcp.conns[c];
        k.state = Listen;
        k.owner = sock as u8 + 1;
        k.backlog = backlog.clamp(1, N_CONN / 2) as u8;
        k.local_port = self.socks.socks[sock].port;
        Ok(0)
    }

    /// 取出一个已经建立的连接, 返回它的新套接字
    pub fn tcp_accept(&mut self, sock: usize, from: &mut NetAddr) -> Result<usize, NetErr> {
        let l = self.tcp.of(sock).filter(|&l| self.tcp.conns[l].state == Listen).ok_or(NetErr::Invalid)?;
        let ready = |&i: &usize| self.tcp.is_child(i, l) && self.tcp.conns[i].synchronized();
        let c = (0..N_CONN).find(ready).ok_or(NetErr::Again)?;
        let s = self.socks.open(Kind::Tcp).ok_or(NetErr::NoSpace)?;
        let k = &mut self.tcp.conns[c];
        self.socks.socks[s].port = k.local_port;
        k.parent = 0;
        k.owner = s as u8 + 1;
        *from = NetAddr { ip: k.remote_ip, port: k.remote_port, ttl: 0 };
        Ok(s)
    }

    /// 第一次调用发出 SYN; 之后反复调用, 建立之前返回 Again
    pub fn tcp_connect(&mut self, phy: &mut dyn Phy, sock: usize, to: NetAddr) -> Result<usize, NetErr> {
        if self.socks.socks[sock].kind != Kind::Tcp || to.port == 0 {
            return Err(NetErr::Invalid);
        }
        if let Some(c) = self.tcp.of(sock) {
            let k = &self.tcp.conns[c];
            return match k.state {
                _ if (k.remote_ip, k.remote_port) != (to.ip, to.port) => Err(NetErr::Invalid),
                SynSent | SynRcvd => Err(NetErr::Again),
                Closed => Err(self.tcp_error(c)),
                _ => Ok(0),
            };
        }
        let local_ip = self.source_for(to.ip)?;
        let local_port = self.socks.socks[sock].port;
        let same = |k: &Conn| {
            k.state != Closed
                && (k.local_port, k.remote_port) == (local_port, to.port)
                && (k.local_ip, k.remote_ip) == (local_ip, to.ip)
        };
        if self.tcp.conns.iter().any(same) {
            return Err(NetErr::AddrInUse);
        }
        let c = self.tcp.alloc().ok_or(NetErr::NoSpace)?;
        let k = &mut self.tcp.conns[c];
        k.owner = sock as u8 + 1;
        k.local_ip = local_ip;
        k.local_port = local_port;
        k.remote_ip = to.ip;
        k.remote_port = to.port;
        let iss = self.tcp.initial_seq(c, self.now);
        let k = &mut self.tcp.conns[c];
        k.state = SynSent;
        k.snd_una = iss;
        k.snd_nxt = iss;
        k.snd_max = iss;
        k.recover = iss;
        k.rcv_nxt = 0;
        k.rcv_adv = 0;
        self.tcp_output(phy, c, false, false);
        Err(NetErr::Again)
    }

    /// 把数据放进发送缓冲区, 返回放进去的字节数; 缓冲区满时返回 Again
    pub(super) fn tcp_write(&mut self, phy: &mut dyn Phy, sock: usize, data: &[u8]) -> Result<usize, NetErr> {
        let c = self.tcp.of(sock).ok_or(NetErr::Invalid)?;
        let k = &mut self.tcp.conns[c];
        match k.state {
            Closed => return Err(self.tcp_error(c)),
            Established | CloseWait => {}
            _ => return Err(NetErr::Invalid),
        }
        let n = data.len().min(SND_BUF - k.s_len as usize);
        if n == 0 && !data.is_empty() {
            return Err(NetErr::Again);
        }
        ring_write(&mut k.sbuf, k.s_head, k.s_len as usize, &data[..n]);
        k.s_len += n as u16;
        self.tcp_output(phy, c, false, false);
        Ok(n)
    }

    /// 读出已经收到的数据; 对方不再发送时返回 0
    pub(super) fn tcp_read(&mut self, phy: &mut dyn Phy, sock: usize, buf: &mut [u8], from: &mut NetAddr) -> Result<usize, NetErr> {
        let c = self.tcp.of(sock).ok_or(NetErr::Invalid)?;
        let k = &mut self.tcp.conns[c];
        *from = NetAddr { ip: k.remote_ip, port: k.remote_port, ttl: 0 };
        if k.r_len > 0 {
            let n = buf.len().min(k.r_len as usize);
            ring_read(&k.rbuf, k.r_head, 0, &mut buf[..n]);
            k.r_head = ((k.r_head as usize + n) % RCV_BUF) as u16;
            k.r_len -= n as u16;
            // 窗口比上次告诉对方的大了许多才专门通知它
            let grown = k.rcv_nxt.wrapping_add(k.rcv_space()).wrapping_sub(k.rcv_adv);
            if grown as usize >= RCV_BUF / 2 && matches!(k.state, Established | FinWait1 | FinWait2) {
                self.tcp_ack(phy, c);
            }
            return Ok(n);
        }
        match k.state {
            Established | FinWait1 | FinWait2 => Err(NetErr::Again),
            CloseWait | Closing | LastAck | TimeWait => Ok(0),
            Closed if k.err == Reason::None => Ok(0), // 正常关闭之后
            Closed => Err(self.tcp_error(c)),
            _ => Err(NetErr::Invalid),
        }
    }

    /// 不再发送: 缓冲区里的数据发完之后发 FIN; 仍然可以接收
    pub fn tcp_shutdown(&mut self, phy: &mut dyn Phy, sock: usize) -> Result<usize, NetErr> {
        let c = self.tcp.of(sock).ok_or(NetErr::Invalid)?;
        let k = &mut self.tcp.conns[c];
        k.state = match k.state {
            Established => FinWait1,
            CloseWait => LastAck,
            Closed => return Err(self.tcp_error(c)),
            FinWait1 | FinWait2 | Closing | LastAck | TimeWait => return Ok(0),
            _ => return Err(NetErr::Invalid),
        };
        self.tcp_output(phy, c, false, false);
        Ok(0)
    }

    /// 套接字关闭: 连接脱离它, 在后台把剩下的数据发完
    pub(super) fn tcp_close(&mut self, phy: &mut dyn Phy, sock: usize) {
        let Some(c) = self.tcp.of(sock) else {
            return;
        };
        if self.tcp.conns[c].state == Listen {
            for i in 0..N_CONN {
                if self.tcp.is_child(i, c) {
                    self.tcp_reset(phy, i); // 没有人会 accept 它们了
                }
            }
            self.tcp.conns[c].reset();
            return;
        }
        if self.tcp.conns[c].r_len > 0 && self.tcp.conns[c].synchronized() {
            self.tcp_reset(phy, c); // 还有数据没有读: 让对方知道它们丢了 (RFC 1122 4.2.2.13)
            return;
        }
        let _ = self.tcp_shutdown(phy, sock);
        let k = &mut self.tcp.conns[c];
        k.owner = 0;
        match k.state {
            Closed | SynSent | SynRcvd => k.reset(),
            FinWait2 => k.timer = self.now + FIN_WAIT_MS,
            _ => {}
        }
    }

    fn tcp_reset(&mut self, phy: &mut dyn Phy, c: usize) {
        let k = &self.tcp.conns[c];
        if k.state != Closed && k.state != TimeWait {
            let seq = k.snd_nxt;
            self.tcp_send(phy, c, RST | ACK, seq, (0, 0));
        }
        self.tcp.conns[c].reset();
    }

    /// 正在使用的连接数 (测试用)
    #[cfg(test)]
    pub fn tcp_in_use(&self) -> usize {
        self.tcp.conns.iter().filter(|k| !k.is_free()).count()
    }
}

impl Conn {
    /// 对方 SYN 中的窗口与 MSS
    fn tcp_peer(&mut self, s: &Seg) {
        self.snd_wnd = s.wnd;
        self.snd_wl1 = s.seq;
        self.snd_wl2 = s.ack;
        if let Some(m) = s.mss {
            self.peer_mss = m.max(64); // 太小的值会让每一段只带几个字节
        }
    }
}

const _: () = assert!(N_SOCK < 255 && N_CONN < 255);
const _: () = assert!(RCV_BUF <= 0xffff); // 没有窗口缩放
