// 来源: 本项目原创，拓展十五（网络）。GPL v2。

//! 协议栈的单元测试 (在宿主机上运行: cargo test --target x86_64-unknown-linux-gnu)
//! 对面是一个假的网卡: 记录发出的帧, 由测试构造收到的帧

use super::socket::{Kind, NetAddr};
use super::wire::*;
use super::*;

const MY_MAC: [u8; 6] = [0x52, 0x54, 0, 0x12, 0x34, 0x56];
const GW_MAC: [u8; 6] = [0x52, 0x55, 10, 0, 2, 2];
const ME: u32 = 0x0a00_020f;
const GW: u32 = 0x0a00_0202;

#[derive(Default)]
struct Fake {
    sent: Vec<Vec<u8>>,
    lo: Vec<Vec<u8>>,
    woken: Vec<usize>,
}

impl Phy for Fake {
    fn tx(&mut self, f: &[u8]) -> bool {
        self.sent.push(f.to_vec());
        true
    }
    fn loopback(&mut self, p: &[u8]) -> bool {
        self.lo.push(p.to_vec());
        true
    }
    fn wake(&mut self, s: usize) {
        self.woken.push(s);
    }
}

fn stack(nic: bool) -> (Box<Stack>, Fake) {
    let mut s = Box::new(Stack::new());
    s.init(nic.then_some(MY_MAC));
    (s, Fake::default())
}

fn arp(op: u16, smac: [u8; 6], sip: u32, tip: u32, dst: [u8; 6]) -> Vec<u8> {
    let mut f = vec![0; 60];
    put_eth(&mut f, dst, smac, ETHERTYPE_ARP);
    let b = &mut f[ETH_HLEN..];
    put16(b, 0, 1);
    put16(b, 2, ETHERTYPE_IP);
    b[4] = 6;
    b[5] = 4;
    put16(b, 6, op);
    b[8..14].copy_from_slice(&smac);
    put32(b, 14, sip);
    put32(b, 24, tip);
    f
}

fn icmp(ty: u8, id: u16, seq: u16, data: &[u8]) -> Vec<u8> {
    let mut m = vec![ty, 0, 0, 0, 0, 0, 0, 0];
    put16(&mut m, 4, id);
    put16(&mut m, 6, seq);
    m.extend_from_slice(data);
    let c = checksum(&m);
    put16(&mut m, 2, c);
    m
}

fn ip_frame(src: u32, dst: u32, proto: u8, payload: &[u8]) -> Vec<u8> {
    let mut f = vec![0; L4];
    put_eth(&mut f, MY_MAC, GW_MAC, ETHERTYPE_IP);
    put_ipv4(&mut f[ETH_HLEN..], src, dst, proto, 64, 1, payload.len());
    f.extend_from_slice(payload);
    f
}

fn to(ip: u32) -> NetAddr {
    NetAddr { ip, port: 0, ttl: 0 }
}

/// 处理排队的回环报文, 直到没有新的
fn drain(s: &mut Stack, phy: &mut Fake) {
    while !phy.lo.is_empty() {
        let p = phy.lo.remove(0);
        s.input_ip(phy, &p, true);
    }
}

#[test]
fn checksum_matches_rfc1071_example() {
    // RFC 1071 第 3 节的例子: 和为 0xddf2
    assert_eq!(checksum(&[0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7]), !0xddf2);
    // 奇数长度按末尾补 0 计算
    assert_eq!(checksum(&[0x12, 0x34, 0x56]), checksum(&[0x12, 0x34, 0x56, 0]));
}

#[test]
fn ipv4_header_round_trip_and_rejects() {
    let f = ip_frame(GW, ME, PROTO_ICMP, b"hello");
    let b = &f[ETH_HLEN..];
    let p = parse_ipv4(b).unwrap();
    assert_eq!((p.src, p.dst, p.proto, p.ttl, p.payload), (GW, ME, PROTO_ICMP, 64, &b"hello"[..]));
    // 任何一个前缀都不能 panic, 并且都被拒绝
    for n in 0..b.len() {
        assert!(parse_ipv4(&b[..n]).is_none());
    }
    // 头部任何一位翻转都能被发现
    for i in 0..IP_HLEN * 8 {
        let mut x = b.to_vec();
        x[i / 8] ^= 1 << (i % 8);
        assert!(parse_ipv4(&x).is_none(), "bit {i}");
    }
    // 末尾有以太网填充: 负载长度以 IP 头部为准
    let mut x = b.to_vec();
    x.extend_from_slice(&[0; 13]);
    assert_eq!(parse_ipv4(&x).unwrap().payload, b"hello");
    // 分片
    let mut x = b.to_vec();
    put16(&mut x, 6, 0x2000);
    put16(&mut x, 10, 0);
    let c = checksum(&x[..IP_HLEN]);
    put16(&mut x, 10, c);
    assert!(parse_ipv4(&x).is_none());
}

#[test]
fn answers_arp_requests_for_our_address_only() {
    let (mut s, mut phy) = stack(true);
    s.input(&mut phy, &arp(1, GW_MAC, GW, ME, BROADCAST_MAC));
    assert_eq!(phy.sent.len(), 1);
    let r = &phy.sent[0];
    assert_eq!((get_mac(r, 0), get_mac(r, 6)), (GW_MAC, MY_MAC));
    let b = &r[ETH_HLEN..];
    assert_eq!((get16(b, 6), get_mac(b, 8), get32(b, 14), get_mac(b, 18), get32(b, 24)), (2, MY_MAC, ME, GW_MAC, GW));
    s.input(&mut phy, &arp(1, GW_MAC, GW, ME + 1, BROADCAST_MAC));
    assert_eq!(phy.sent.len(), 1);
    // 没有请求过的地址不进缓存
    assert!(s.arp.entries.iter().all(|e| e.state == 0));
}

#[test]
fn ping_waits_for_arp_then_delivers_reply() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    let id = s.socks.socks[k].port;
    let msg = icmp(8, 0, 7, b"payload");
    assert_eq!(s.send_to(&mut phy, k, &msg, to(GW)), Ok(msg.len()));
    // 第一帧是 ARP 请求, 报文暂存
    assert_eq!(phy.sent.len(), 1);
    assert_eq!(get16(&phy.sent[0], 12), ETHERTYPE_ARP);
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    assert_eq!(phy.sent.len(), 2);
    let f = phy.sent[1].clone();
    assert_eq!((get_mac(&f, 0), get_mac(&f, 6)), (GW_MAC, MY_MAC));
    let p = parse_ipv4(&f[ETH_HLEN..]).unwrap();
    assert_eq!((p.src, p.dst, p.proto), (ME, GW, PROTO_ICMP));
    assert_eq!(p.payload, &icmp(8, id, 7, b"payload")[..]); // 标识符与校验和由协议栈填写

    let mut buf = [0; 100];
    let mut from = NetAddr::default();
    assert_eq!(s.recv_from(&mut phy, k, &mut buf, &mut from), Err(NetErr::Again));
    // 别人的应答 (标识符不同) 不会交给它
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &icmp(0, id + 1, 7, b"payload")));
    assert!(phy.woken.is_empty());
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &icmp(0, id, 7, b"payload")));
    assert_eq!(phy.woken, [k]);
    assert_eq!(s.recv_from(&mut phy, k, &mut buf, &mut from), Ok(15));
    assert_eq!((from, &buf[8..15]), (NetAddr { ip: GW, port: 0, ttl: 64 }, &b"payload"[..]));
    // 第二次直接发送, 不再请求
    s.send_to(&mut phy, k, &msg, to(0x0808_0808)).unwrap(); // 其他网段交给网关
    assert_eq!(get_mac(&phy.sent[2], 0), GW_MAC);
    assert_eq!(get32(&phy.sent[2], ETH_HLEN + 16), 0x0808_0808);
}

#[test]
fn arp_retries_then_gives_up() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    s.send_to(&mut phy, k, &icmp(8, 0, 1, b""), to(GW)).unwrap();
    for t in 1..100 {
        s.now = t * 100;
        s.tick(&mut phy);
    }
    assert_eq!(phy.sent.len(), 3);
    assert!(phy.sent.iter().all(|f| get16(f, 12) == ETHERTYPE_ARP));
    // 放弃之后迟到的应答不会把旧报文发出去
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    assert_eq!(phy.sent.len(), 3);
}

#[test]
fn arp_cache_expires_and_replaces_oldest() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    let msg = icmp(8, 0, 1, b"");
    s.send_to(&mut phy, k, &msg, to(GW)).unwrap();
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    s.now = 60_001;
    phy.sent.clear();
    s.send_to(&mut phy, k, &msg, to(GW)).unwrap();
    assert_eq!(get16(&phy.sent[0], 12), ETHERTYPE_ARP);
    // 地址比表项多: 不 panic, 最近的仍然可用
    for i in 0..20 {
        s.now += 1;
        s.send_to(&mut phy, k, &msg, to(GW + 10 + i)).unwrap();
    }
    phy.sent.clear();
    s.input(&mut phy, &arp(2, [9; 6], GW + 29, ME, MY_MAC));
    assert_eq!(get_mac(&phy.sent[0], 0), [9; 6]);
}

#[test]
fn replies_to_echo_requests() {
    let (mut s, mut phy) = stack(true);
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &icmp(8, 3, 4, b"abc")));
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    let p = parse_ipv4(&phy.sent[1][ETH_HLEN..]).unwrap();
    assert_eq!((p.dst, p.payload), (GW, &icmp(0, 3, 4, b"abc")[..]));
    // 校验和错误的请求被丢弃
    let mut bad = icmp(8, 3, 4, b"abc");
    bad[9] ^= 1;
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &bad));
    assert_eq!((phy.sent.len(), s.stats.rx_dropped), (2, 1));
}

#[test]
fn loopback_works_without_a_nic() {
    let (mut s, mut phy) = stack(false);
    let k = s.socks.open(Kind::Icmp).unwrap();
    s.send_to(&mut phy, k, &icmp(8, 0, 1, b"x"), to(LOCALHOST)).unwrap();
    drain(&mut s, &mut phy);
    let (mut buf, mut from) = ([0; 64], NetAddr::default());
    assert_eq!(s.recv_from(&mut phy, k, &mut buf, &mut from), Ok(9));
    assert_eq!((from.ip, buf[0], buf[8]), (LOCALHOST, 0, b'x'));
    assert_eq!(s.send_to(&mut phy, k, &icmp(8, 0, 1, b"x"), to(GW)), Err(NetErr::Unreachable));
    assert!(phy.sent.is_empty());
}

#[test]
fn loopback_addresses_from_the_wire_are_dropped() {
    let (mut s, mut phy) = stack(true);
    s.input(&mut phy, &ip_frame(LOCALHOST, ME, PROTO_ICMP, &icmp(8, 1, 1, b"")));
    s.input(&mut phy, &ip_frame(GW, LOCALHOST, PROTO_ICMP, &icmp(8, 1, 1, b"")));
    s.input(&mut phy, &ip_frame(GW, ME + 1, PROTO_ICMP, &icmp(8, 1, 1, b"")));
    assert!(phy.sent.is_empty() && phy.lo.is_empty());
    assert_eq!(s.stats.rx_dropped, 3);
}

#[test]
fn icmp_errors_reach_the_sender() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    let id = s.socks.socks[k].port;
    // 错误报文里引用了我们发出的请求
    let orig = ip_frame(ME, 0x0808_0808, PROTO_ICMP, &icmp(8, id, 1, b""));
    let err = icmp(3, 0, 0, &orig[ETH_HLEN..]);
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &err));
    let (mut buf, mut from) = ([0; 64], NetAddr::default());
    assert!(s.recv_from(&mut phy, k, &mut buf, &mut from).is_ok());
    assert_eq!((buf[0], from.ip), (3, GW));
    // 引用的内容不完整: 丢弃
    for n in 0..28 {
        let err = icmp(3, 0, 0, &orig[ETH_HLEN..ETH_HLEN + n]);
        s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &err));
    }
    assert_eq!(s.recv_from(&mut phy, k, &mut buf, &mut from), Err(NetErr::Again));
}

#[test]
fn a_full_socket_does_not_starve_others() {
    let (mut s, mut phy) = stack(false);
    let a = s.socks.open(Kind::Icmp).unwrap();
    let b = s.socks.open(Kind::Icmp).unwrap();
    for _ in 0..200 {
        s.send_to(&mut phy, a, &icmp(8, 0, 1, &[1; 1000]), to(LOCALHOST)).unwrap();
        drain(&mut s, &mut phy);
    }
    s.send_to(&mut phy, b, &icmp(8, 0, 2, b"b"), to(LOCALHOST)).unwrap();
    drain(&mut s, &mut phy);
    let (mut buf, mut from) = ([0; 1480], NetAddr::default());
    assert_eq!(s.recv_from(&mut phy, b, &mut buf, &mut from), Ok(9));
    let mut n = 0;
    while s.recv_from(&mut phy, a, &mut buf, &mut from).is_ok() {
        n += 1;
    }
    assert_eq!(n, 16);
    // 关闭时归还全部缓冲区: 反复打开、收满、关闭也不会用尽
    for _ in 0..50 {
        let k = s.socks.open(Kind::Icmp).unwrap();
        for _ in 0..16 {
            s.send_to(&mut phy, k, &icmp(8, 0, 1, b""), to(LOCALHOST)).unwrap();
        }
        drain(&mut s, &mut phy);
        s.close(&mut phy, k);
    }
    for _ in 0..16 {
        s.send_to(&mut phy, b, &icmp(8, 0, 2, b"b"), to(LOCALHOST)).unwrap();
    }
    drain(&mut s, &mut phy);
    for _ in 0..16 {
        assert!(s.recv_from(&mut phy, b, &mut buf, &mut from).is_ok());
    }
}

#[test]
fn bad_requests_are_rejected() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    assert_eq!(s.send_to(&mut phy, k, &[8; 7], to(GW)), Err(NetErr::Invalid));
    assert_eq!(s.send_to(&mut phy, k, &icmp(0, 1, 1, b""), to(GW)), Err(NetErr::Invalid)); // 不能伪造应答
    assert_eq!(s.send_to(&mut phy, k, &icmp(8, 1, 1, &[0; 1473]), to(GW)), Err(NetErr::TooBig));
    assert!(s.send_to(&mut phy, k, &icmp(8, 1, 1, &[0; 1472]), to(GW)).is_ok());
    while s.socks.open(Kind::Icmp).is_some() {}
    s.close(&mut phy, k);
    assert_eq!(s.socks.open(Kind::Icmp), Some(k));
}

/// 随机内容与随机截断的帧: 不 panic (越界读写在 Rust 里会 panic)
#[test]
fn random_frames_do_not_panic() {
    let (mut s, mut phy) = stack(true);
    let k = s.socks.open(Kind::Icmp).unwrap();
    let id = s.socks.socks[k].port;
    let k = s.socks.open(Kind::Udp).unwrap();
    let u = s.socks.socks[k].port;
    let samples = [
        arp(2, GW_MAC, GW, ME, MY_MAC),
        ip_frame(GW, ME, PROTO_ICMP, &icmp(0, id, 7, b"payload")),
        ip_frame(GW, ME, PROTO_ICMP, &icmp(3, 0, 0, &ip_frame(ME, GW, 1, &icmp(8, id, 1, b""))[14..])),
        ip_frame(GW, ME, PROTO_UDP, &udp(GW, ME, 53, u, b"datagram")),
        ip_frame(GW, ME, PROTO_ICMP, &icmp(3, 0, 0, &ip_frame(ME, GW, PROTO_UDP, &udp(ME, GW, u, 53, b""))[14..])),
    ];
    let mut x = 0x2545_f491_4f6c_dd1du64;
    let mut rnd = || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        x as usize
    };
    for _ in 0..200_000 {
        let mut f = samples[rnd() % samples.len()].clone();
        for _ in 0..rnd() % 4 {
            let i = 12 + rnd() % (f.len() - 12);
            f[i] = rnd() as u8;
        }
        f.truncate(rnd() % (f.len() + 1) + f.len() * (rnd() % 2));
        s.input(&mut phy, &f);
        phy.sent.clear();
        phy.lo.clear();
    }
}

fn udp(src: u32, dst: u32, sport: u16, dport: u16, data: &[u8]) -> Vec<u8> {
    let mut d = vec![0; UDP_HLEN];
    put16(&mut d, 0, sport);
    put16(&mut d, 2, dport);
    put16(&mut d, 4, (UDP_HLEN + data.len()) as u16);
    d.extend_from_slice(data);
    let c = l4_checksum(src, dst, PROTO_UDP, &d);
    put16(&mut d, 6, c);
    d
}

#[test]
fn udp_loopback_and_ports() {
    let (mut s, mut phy) = stack(false);
    let a = s.socks.open(Kind::Udp).unwrap();
    let b = s.socks.open(Kind::Udp).unwrap();
    assert_eq!(s.bind(a, 53), Ok(53));
    assert_eq!(s.bind(b, 53), Err(NetErr::AddrInUse));
    assert_eq!(s.bind(a, 53), Ok(53)); // 重复绑定同一个端口没有关系
    let bport = s.bind(b, 0).unwrap() as u16;
    let mut buf = [0; 2000];
    let mut from = NetAddr::default();
    for n in [0, 1, 7, 512, PKT_MAX - UDP_HLEN] {
        let msg: Vec<u8> = (0..n).map(|i| i as u8).collect();
        assert_eq!(s.send_to(&mut phy, b, &msg, NetAddr { ip: LOCALHOST, port: 53, ttl: 0 }), Ok(n));
        drain(&mut s, &mut phy);
        assert_eq!(s.recv_from(&mut phy, a, &mut buf, &mut from), Ok(n));
        assert_eq!((&buf[..n], from.ip, from.port), (&msg[..], LOCALHOST, bport));
    }
    let big = vec![0; PKT_MAX - UDP_HLEN + 1];
    assert_eq!(s.send_to(&mut phy, b, &big, NetAddr { ip: LOCALHOST, port: 53, ttl: 0 }), Err(NetErr::TooBig));
    assert_eq!(s.send_to(&mut phy, b, b"x", to(LOCALHOST)), Err(NetErr::Invalid));
    // ICMP 套接字没有端口
    let c = s.socks.open(Kind::Icmp).unwrap();
    assert_eq!(s.bind(c, 80), Err(NetErr::Invalid));
}

#[test]
fn udp_rejects_damaged_datagrams() {
    let (mut s, mut phy) = stack(true);
    let a = s.socks.open(Kind::Udp).unwrap();
    s.bind(a, 1000).unwrap();
    let d = udp(GW, ME, 7, 1000, b"abcde");
    let mut buf = [0; 100];
    let mut from = NetAddr::default();
    for bit in 0..d.len() * 8 {
        let mut x = d.clone();
        x[bit / 8] ^= 1 << (bit % 8);
        s.input(&mut phy, &ip_frame(GW, ME, PROTO_UDP, &x));
        assert_eq!(s.recv_from(&mut phy, a, &mut buf, &mut from), Err(NetErr::Again), "bit {bit}");
    }
    for n in 0..d.len() {
        s.input(&mut phy, &ip_frame(GW, ME, PROTO_UDP, &d[..n]));
        assert_eq!(s.recv_from(&mut phy, a, &mut buf, &mut from), Err(NetErr::Again));
    }
    // 没有计算校验和的报文是合法的; 末尾多余的字节忽略
    let mut x = d.clone();
    put16(&mut x, 6, 0);
    x.extend_from_slice(b"padding");
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_UDP, &x));
    assert_eq!(s.recv_from(&mut phy, a, &mut buf, &mut from), Ok(5));
    assert_eq!((&buf[..5], from.ip, from.port), (&b"abcde"[..], GW, 7));
}

#[test]
fn udp_unused_port_is_reported_to_the_sender() {
    let (mut s, mut phy) = stack(true);
    // 本机: 一来一回都经过回环
    let a = s.socks.open(Kind::Udp).unwrap();
    s.send_to(&mut phy, a, b"anyone?", NetAddr { ip: LOCALHOST, port: 9, ttl: 0 }).unwrap();
    drain(&mut s, &mut phy);
    assert_eq!(phy.woken, [a]);
    let mut from = NetAddr::default();
    assert_eq!(s.recv_from(&mut phy, a, &mut [0; 10], &mut from), Err(NetErr::Refused));
    assert_eq!(s.recv_from(&mut phy, a, &mut [0; 10], &mut from), Err(NetErr::Again)); // 只报告一次

    // 别人发到没有人接收的端口: 回一个引用原报文的 ICMP
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    s.arp.lookup(GW, &[0; 60], 0);
    s.input(&mut phy, &arp(2, GW_MAC, GW, ME, MY_MAC));
    phy.sent.clear();
    let f = ip_frame(GW, ME, PROTO_UDP, &udp(GW, ME, 7, 9, b"hello"));
    s.input(&mut phy, &f);
    let ip = parse_ipv4(&phy.sent[0][ETH_HLEN..]).unwrap();
    assert_eq!((ip.dst, ip.proto, ip.payload[0], ip.payload[1]), (GW, PROTO_ICMP, 3, 3));
    assert_eq!(checksum(ip.payload), 0);
    assert_eq!(ip.payload[8..], f[ETH_HLEN..ETH_HLEN + IP_HLEN + 8]);
}

/* ---------------- TCP ---------------- */

use super::tcp::{MSS, RCV_BUF, SND_BUF};

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> usize {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 8) as usize
    }
    fn chance(&mut self, percent: usize) -> bool {
        self.next() % 100 < percent
    }
}

/// 两台主机和它们之间的网线; 网线按概率丢失、重复、打乱帧
struct Pair {
    a: Box<Stack>, // ME
    b: Box<Stack>, // GW
    pa: Fake,
    pb: Fake,
    now: u64,
    rng: Rng,
    loss: usize,
    dup: usize,
    reorder: usize,
}

impl Pair {
    fn new(seed: u64) -> Self {
        let (mut a, pa) = stack(true);
        let (mut b, pb) = stack(true);
        b.cfg.ip = GW;
        b.cfg.mac = GW_MAC;
        a.tcp_seed(seed as u32);
        b.tcp_seed(!seed as u32);
        Pair { a, b, pa, pb, now: 1, rng: Rng(seed | 1), loss: 0, dup: 0, reorder: 0 }
    }

    fn set_now(&mut self, now: u64) {
        self.now = now;
        self.a.now = now;
        self.b.now = now;
    }

    /// 送完网线上的帧 (包括因此产生的新的帧)
    fn settle(&mut self) {
        for _ in 0..10_000 {
            if self.pa.sent.is_empty() && self.pb.sent.is_empty() {
                return;
            }
            for dir in 0..2 {
                let mut frames = std::mem::take(if dir == 0 { &mut self.pa.sent } else { &mut self.pb.sent });
                for i in 1..frames.len() {
                    if self.rng.chance(self.reorder) {
                        frames.swap(i - 1, i);
                    }
                }
                // 重传不能越滚越多 (每个重发的段又引出重复的确认)
                assert!(frames.len() < 200, "{} frames on the wire", frames.len());
                for f in frames {
                    if self.rng.chance(self.loss) {
                        continue;
                    }
                    for _ in 0..1 + self.rng.chance(self.dup) as usize {
                        if dir == 0 {
                            self.b.input(&mut self.pb, &f);
                        } else {
                            self.a.input(&mut self.pa, &f);
                        }
                    }
                }
            }
        }
        panic!("the two hosts never stop talking");
    }

    /// 过去 ms 毫秒
    fn pass(&mut self, ms: u64) {
        for _ in 0..ms / 100 {
            self.set_now(self.now + 100);
            self.a.tick(&mut self.pa);
            self.b.tick(&mut self.pb);
            self.settle();
        }
    }

    /// b 在 80 端口监听, a 连接它, 返回两端的套接字与监听套接字
    fn connect(&mut self) -> (usize, usize, usize) {
        let l = self.b.socks.open(Kind::Tcp).unwrap();
        self.b.bind(l, 80).unwrap();
        self.b.tcp_listen(l, 4).unwrap();
        let c = self.a.socks.open(Kind::Tcp).unwrap();
        let mut from = NetAddr::default();
        for _ in 0..300 {
            let r = self.a.tcp_connect(&mut self.pa, c, PEER);
            self.settle();
            if r == Ok(0) {
                // 最后一个确认可能丢了, 由对方重发 SYN 来补
                if let Ok(s) = self.b.tcp_accept(l, &mut from) {
                    assert_eq!((from.ip, from.port), (ME, self.a.socks.socks[c].port));
                    return (c, s, l);
                }
            }
            assert!(matches!(r, Ok(0) | Err(NetErr::Again)), "{r:?}");
            self.pass(100);
        }
        panic!("no connection");
    }

    fn read_a(&mut self, s: usize, n: usize) -> Result<Vec<u8>, NetErr> {
        let mut v = vec![0; n];
        let n = self.a.recv_from(&mut self.pa, s, &mut v, &mut NetAddr::default())?;
        v.truncate(n);
        Ok(v)
    }
    fn read_b(&mut self, s: usize, n: usize) -> Result<Vec<u8>, NetErr> {
        let mut v = vec![0; n];
        let n = self.b.recv_from(&mut self.pb, s, &mut v, &mut NetAddr::default())?;
        v.truncate(n);
        Ok(v)
    }
    fn write_a(&mut self, s: usize, d: &[u8]) -> Result<usize, NetErr> {
        self.a.send_to(&mut self.pa, s, d, to(0))
    }
    fn write_b(&mut self, s: usize, d: &[u8]) -> Result<usize, NetErr> {
        self.b.send_to(&mut self.pb, s, d, to(0))
    }
}

const PEER: NetAddr = NetAddr { ip: GW, port: 80, ttl: 0 };

fn pattern(n: usize, k: usize) -> Vec<u8> {
    (0..n).map(|i| (i * 31 + i / 251 + k) as u8).collect()
}

/// 双方同时各发 total 字节, 读写的大小随机; 检查内容, 正常关闭, 最后连接全部释放
fn exchange(p: &mut Pair, total: usize) {
    // 握手时丢得太多会放弃连接, 那是正常的, 不是这里要测的
    let loss = p.loss;
    p.loss = loss.min(5);
    let (c, s, l) = p.connect();
    p.loss = loss;
    let (da, db) = (pattern(total, 1), pattern(total, 2));
    let (mut wa, mut wb, mut ra, mut rb) = (0, 0, Vec::new(), Vec::new());
    let (mut eof_a, mut eof_b) = (false, false);
    let mut rounds = 0;
    while !(eof_a && eof_b) {
        rounds += 1;
        assert!(rounds < 200_000, "stuck at {wa} {wb} {} {}", ra.len(), rb.len());
        if wa < total {
            let n = (1 + p.rng.next() % 3000).min(total - wa);
            match p.write_a(c, &da[wa..wa + n]) {
                Ok(n) => wa += n,
                e => assert_eq!(e, Err(NetErr::Again)),
            }
            if wa == total {
                p.a.tcp_shutdown(&mut p.pa, c).unwrap();
            }
        }
        if wb < total {
            let n = (1 + p.rng.next() % 3000).min(total - wb);
            match p.write_b(s, &db[wb..wb + n]) {
                Ok(n) => wb += n,
                e => assert_eq!(e, Err(NetErr::Again)),
            }
            if wb == total {
                p.b.tcp_shutdown(&mut p.pb, s).unwrap();
            }
        }
        p.settle();
        let n = 1 + p.rng.next() % 4000;
        match p.read_a(c, n) {
            Ok(v) if v.is_empty() => eof_a = true,
            Ok(v) => ra.extend(v),
            e => assert_eq!(e, Err(NetErr::Again)),
        }
        let n = 1 + p.rng.next() % 4000;
        match p.read_b(s, n) {
            Ok(v) if v.is_empty() => eof_b = true,
            Ok(v) => rb.extend(v),
            e => assert_eq!(e, Err(NetErr::Again)),
        }
        if p.rng.chance(30) {
            p.pass(100);
        }
    }
    assert!(ra == db && rb == da);
    p.a.close(&mut p.pa, c);
    p.b.close(&mut p.pb, s);
    p.b.close(&mut p.pb, l);
    p.pass(120_000);
    assert_eq!((p.a.tcp_in_use(), p.b.tcp_in_use()), (0, 0));
}

#[test]
fn tcp_transfers_on_a_perfect_wire() {
    let mut p = Pair::new(1);
    exchange(&mut p, 300_000);
}

#[test]
fn tcp_survives_loss_duplication_and_reordering() {
    for seed in 1..=60 {
        let mut p = Pair::new(0x9e37_79b9_7f4a_7c15u64.wrapping_mul(seed));
        p.loss = (seed % 4) as usize * 5;
        p.dup = (seed % 3) as usize * 10;
        p.reorder = (seed % 5) as usize * 10;
        exchange(&mut p, 60_000);
    }
}

/// 一帧中的 TCP 段
fn seg(f: &[u8]) -> &[u8] {
    parse_ipv4(&f[ETH_HLEN..]).unwrap().payload
}

#[test]
fn tcp_sequence_numbers_wrap() {
    // 初始序号每毫秒增加 250: 先看一次它是多少, 再选一个时刻, 使它离回绕只有几千
    let mut p = Pair::new(77);
    let c = p.a.socks.open(Kind::Tcp).unwrap();
    p.set_now(0);
    let _ = p.a.tcp_connect(&mut p.pa, c, PEER);
    p.b.input(&mut p.pb, &p.pa.sent[0].clone()); // ARP
    p.a.input(&mut p.pa, &p.pb.sent[0].clone());
    let iss = get32(seg(&p.pa.sent[1]), 4);
    let mut p = Pair::new(77);
    p.set_now((u32::MAX - iss) as u64 / 250 - 20);
    exchange(&mut p, 100_000);
}

#[test]
fn tcp_connection_failures() {
    let mut p = Pair::new(5);
    let c = p.a.socks.open(Kind::Tcp).unwrap();
    // 端口没有人监听
    assert_eq!(p.a.tcp_connect(&mut p.pa, c, PEER), Err(NetErr::Again));
    assert_eq!(p.read_a(c, 10), Err(NetErr::Invalid));
    p.settle();
    assert_eq!(p.pa.woken, [c]);
    assert_eq!(p.a.tcp_connect(&mut p.pa, c, PEER), Err(NetErr::Refused));
    assert_eq!(p.write_a(c, b"x"), Err(NetErr::Refused));
    p.a.close(&mut p.pa, c);
    assert_eq!(p.a.tcp_in_use(), 0);
    // 没有回应: 重发几次之后放弃
    p.loss = 100;
    let c = p.a.socks.open(Kind::Tcp).unwrap();
    assert_eq!(p.a.tcp_connect(&mut p.pa, c, PEER), Err(NetErr::Again));
    p.pass(60_000);
    assert_eq!(p.a.tcp_connect(&mut p.pa, c, PEER), Err(NetErr::TimedOut));
    // 参数
    let d = p.a.socks.open(Kind::Udp).unwrap();
    assert_eq!(p.a.tcp_connect(&mut p.pa, d, PEER), Err(NetErr::Invalid));
    assert_eq!(p.a.tcp_listen(d, 1), Err(NetErr::Invalid));
    let e = p.a.socks.open(Kind::Tcp).unwrap();
    assert_eq!(p.a.tcp_connect(&mut p.pa, e, to(GW)), Err(NetErr::Invalid));
    assert_eq!(p.a.tcp_accept(e, &mut NetAddr::default()), Err(NetErr::Invalid));
    assert_eq!(p.a.tcp_shutdown(&mut p.pa, e), Err(NetErr::Invalid));
    p.a.tcp_listen(e, 1).unwrap();
    assert_eq!(p.a.bind(e, 99), Err(NetErr::Invalid));
    assert_eq!(p.a.tcp_connect(&mut p.pa, e, PEER), Err(NetErr::Invalid));
    let (mut s, mut phy) = stack(false);
    let c = s.socks.open(Kind::Tcp).unwrap();
    assert_eq!(s.tcp_connect(&mut phy, c, PEER), Err(NetErr::Unreachable));
}

#[test]
fn tcp_half_close() {
    let mut p = Pair::new(6);
    let (c, s, _) = p.connect();
    p.write_a(c, b"request").unwrap();
    p.a.tcp_shutdown(&mut p.pa, c).unwrap();
    assert_eq!(p.a.tcp_shutdown(&mut p.pa, c), Ok(0));
    assert_eq!(p.write_a(c, b"x"), Err(NetErr::Invalid));
    p.settle();
    assert_eq!(p.read_b(s, 100).unwrap(), b"request");
    assert_eq!(p.read_b(s, 100).unwrap(), b"");
    p.pass(30_000); // 另一个方向仍然可用, 没有时间限制
    p.write_b(s, b"answer").unwrap();
    p.b.close(&mut p.pb, s);
    p.settle();
    assert_eq!(p.read_a(c, 100).unwrap(), b"answer");
    assert_eq!(p.read_a(c, 100).unwrap(), b"");
    p.pass(10_000);
    assert_eq!(p.read_a(c, 100).unwrap(), b""); // TIME_WAIT 结束之后仍然是文件结尾
}

#[test]
fn tcp_zero_window_is_probed() {
    let mut p = Pair::new(7);
    let (c, s, _) = p.connect();
    let data = pattern(RCV_BUF + SND_BUF, 3);
    let mut w = 0;
    while w < data.len() {
        w += p.write_a(c, &data[w..]).unwrap();
        p.settle();
    }
    assert_eq!(p.write_a(c, b"x"), Err(NetErr::Again));
    p.pass(120_000); // 接收者很久不读: 连接不会因为超时而中断
    let mut got = p.read_b(s, RCV_BUF).unwrap();
    assert_eq!(got.len(), RCV_BUF);
    p.pb.sent.clear(); // 窗口打开的通知丢了, 靠探测恢复
    p.pass(30_000);
    while let Ok(v) = p.read_b(s, 5000) {
        got.extend(v);
        p.settle();
    }
    assert!(got == data);
}

#[test]
fn tcp_peer_that_never_reads_cannot_hold_a_closed_connection() {
    let mut p = Pair::new(13);
    let (c, _, _) = p.connect();
    for _ in 0..10 {
        let _ = p.write_a(c, &[1; 5000]);
        p.settle();
    }
    p.a.close(&mut p.pa, c);
    p.pass(30_000);
    assert_eq!(p.a.tcp_in_use(), 1); // 先等一段时间
    p.pass(120_000);
    assert_eq!(p.a.tcp_in_use(), 0);
}

#[test]
fn tcp_small_reads_do_not_cause_small_segments() {
    let mut p = Pair::new(8);
    let (c, s, _) = p.connect();
    let data = pattern(100_000, 4);
    let (mut w, mut r, mut segs) = (0, 0, 0);
    while r < data.len() {
        if w < data.len() {
            w += p.write_a(c, &data[w..]).unwrap_or(0);
        }
        segs += p.pa.sent.iter().filter(|f| f.len() > L4 + 20).count();
        p.settle();
        r += p.read_b(s, 100).unwrap_or_default().len(); // 每次只读 100 字节
        segs += p.pa.sent.len();
        p.settle();
        if p.rng.chance(1) {
            p.pass(100);
        }
    }
    assert!(segs < 100_000 / MSS * 3, "{segs} segments");
}

#[test]
fn tcp_reset_and_unread_data() {
    let mut p = Pair::new(9);
    let (c, s, l) = p.connect();
    p.write_a(c, b"never read").unwrap();
    p.settle();
    p.b.close(&mut p.pb, s); // 有数据没有读就关闭: 对方得到"连接被中断"
    p.settle();
    assert_eq!(p.read_a(c, 10), Err(NetErr::Reset));
    assert_eq!(p.write_a(c, b"x"), Err(NetErr::Reset));
    p.a.close(&mut p.pa, c);
    // 关闭监听者: 还没有 accept 的连接也中断
    let c = p.a.socks.open(Kind::Tcp).unwrap();
    let _ = p.a.tcp_connect(&mut p.pa, c, PEER);
    p.settle();
    assert_eq!(p.a.tcp_connect(&mut p.pa, c, PEER), Ok(0));
    p.b.close(&mut p.pb, l);
    p.settle();
    assert_eq!(p.read_a(c, 10), Err(NetErr::Reset));
    p.a.close(&mut p.pa, c);
    assert_eq!((p.a.tcp_in_use(), p.b.tcp_in_use()), (0, 0));
}

#[test]
fn tcp_backlog_limits_waiting_connections() {
    let mut p = Pair::new(10);
    let l = p.b.socks.open(Kind::Tcp).unwrap();
    p.b.bind(l, 80).unwrap();
    p.b.tcp_listen(l, 2).unwrap();
    let c: Vec<usize> = (0..3).map(|_| p.a.socks.open(Kind::Tcp).unwrap()).collect();
    for &c in &c {
        let _ = p.a.tcp_connect(&mut p.pa, c, PEER);
        p.settle();
    }
    let r: Vec<_> = c.iter().map(|&c| p.a.tcp_connect(&mut p.pa, c, PEER)).collect();
    assert_eq!(r, [Ok(0), Ok(0), Err(NetErr::Again)]);
    // 取走一个之后, 第三个重发 SYN 就能连上
    let mut from = NetAddr::default();
    p.b.tcp_accept(l, &mut from).unwrap();
    p.pass(5_000);
    assert_eq!(p.a.tcp_connect(&mut p.pa, c[2], PEER), Ok(0));
    p.b.tcp_accept(l, &mut from).unwrap();
    p.b.tcp_accept(l, &mut from).unwrap();
    assert_eq!(p.b.tcp_accept(l, &mut from), Err(NetErr::Again));
}

#[test]
fn tcp_simultaneous_open() {
    let mut p = Pair::new(11);
    let (a, b) = (p.a.socks.open(Kind::Tcp).unwrap(), p.b.socks.open(Kind::Tcp).unwrap());
    p.a.bind(a, 500).unwrap();
    p.b.bind(b, 600).unwrap();
    let (ta, tb) = (NetAddr { ip: GW, port: 600, ttl: 0 }, NetAddr { ip: ME, port: 500, ttl: 0 });
    let _ = p.a.tcp_connect(&mut p.pa, a, ta);
    let _ = p.b.tcp_connect(&mut p.pb, b, tb);
    p.pass(3_000);
    assert_eq!((p.a.tcp_connect(&mut p.pa, a, ta), p.b.tcp_connect(&mut p.pb, b, tb)), (Ok(0), Ok(0)));
    p.write_a(a, b"hi").unwrap();
    p.settle();
    assert_eq!(p.read_b(b, 10).unwrap(), b"hi");
}

fn tcp_seg(src: u32, dst: u32, ports: (u16, u16), seq: u32, ack: u32, flags: u8, data: &[u8]) -> Vec<u8> {
    let mut b = vec![0; 20];
    put16(&mut b, 0, ports.0);
    put16(&mut b, 2, ports.1);
    put32(&mut b, 4, seq);
    put32(&mut b, 8, ack);
    b[12] = 5 << 4;
    b[13] = flags;
    put16(&mut b, 14, 8000);
    b.extend_from_slice(data);
    let c = l4_checksum(src, dst, PROTO_TCP, &b);
    put16(&mut b, 16, c);
    b
}

#[test]
fn tcp_ignores_forged_segments() {
    let mut p = Pair::new(12);
    let (c, s, _) = p.connect();
    let port = p.a.socks.socks[c].port;
    p.write_a(c, b"1").unwrap();
    let (seq, ack) = (get32(seg(&p.pa.sent[0]), 4) + 1, get32(seg(&p.pa.sent[0]), 8));
    p.settle();
    assert_eq!(p.read_b(s, 10).unwrap(), b"1");
    // 伪造的 RST、SYN、数据: 序号不对的都不影响连接
    for (seq, flags) in [(seq + 1, 4), (seq + 5000, 4), (seq - 1, 4), (seq, 2), (seq + 99_999, 16), (seq - 1, 16)] {
        let t = tcp_seg(ME, GW, (port, 80), seq, ack, flags, b"");
        p.b.input(&mut p.pb, &to_gw(&ip_frame(ME, GW, PROTO_TCP, &t)));
    }
    // 确认了没有发送过的数据
    let t = tcp_seg(ME, GW, (port, 80), seq, ack + 5, 16, b"bad");
    p.b.input(&mut p.pb, &to_gw(&ip_frame(ME, GW, PROTO_TCP, &t)));
    p.settle();
    assert_eq!(p.read_b(s, 10), Err(NetErr::Again));
    p.write_a(c, b"2").unwrap();
    p.settle();
    assert_eq!(p.read_b(s, 10).unwrap(), b"2");
    // 序号恰好正确的 RST 有效
    let t = tcp_seg(ME, GW, (port, 80), seq + 1, ack, 4, b"");
    p.b.input(&mut p.pb, &to_gw(&ip_frame(ME, GW, PROTO_TCP, &t)));
    assert_eq!(p.read_b(s, 10), Err(NetErr::Reset));
}

/// ip_frame 是发给 ME 的, 改成发给 GW
fn to_gw(f: &[u8]) -> Vec<u8> {
    let mut f = f.to_vec();
    f[..6].copy_from_slice(&GW_MAC);
    f
}

/// 各种状态下收到序号接近、标志随机的段: 不 panic, 不会无休止地互相应答, 最后连接全部释放
#[test]
fn tcp_random_segments() {
    for seed in 1..=300u64 {
        let mut p = Pair::new(0x2545_f491_4f6c_dd1du64.wrapping_mul(seed));
        let (c, s, l) = p.connect();
        let port = p.a.socks.socks[c].port;
        p.write_a(c, b"1").unwrap();
        let (seq, ack) = (get32(seg(&p.pa.sent[0]), 4), get32(seg(&p.pa.sent[0]), 8));
        p.settle();
        for i in 0..200 {
            let near = |r: usize| ((r % 64) as u32 * [1, 1, 1, 500][r / 64 % 4]).wrapping_sub(8 * (r / 256 % 4) as u32);
            let (x, y, fl, n) = (p.rng.next(), p.rng.next(), p.rng.next(), p.rng.next() % 40);
            let flags = if fl % 4 == 0 { (fl >> 8) as u8 } else { 16 | (fl >> 8 & 1) as u8 };
            let mut t = tcp_seg(ME, GW, (port, 80), seq.wrapping_add(near(x)), ack.wrapping_add(near(y)), flags, &vec![7; n]);
            if fl % 16 == 1 {
                let i = p.rng.next() % t.len();
                t[i] = y as u8; // 损坏的头部, 校验和重新算对
                put16(&mut t, 16, 0);
                let c = l4_checksum(ME, GW, PROTO_TCP, &t);
                put16(&mut t, 16, c);
            }
            p.b.input(&mut p.pb, &to_gw(&ip_frame(ME, GW, PROTO_TCP, &t)));
            match i % 40 {
                10 => drop(p.write_b(s, &[1; 3000])),
                20 => drop(p.read_b(s, 1000)),
                30 if seed % 2 == 0 => drop(p.b.tcp_shutdown(&mut p.pb, s)),
                _ => {}
            }
            p.settle();
        }
        p.a.close(&mut p.pa, c);
        p.b.close(&mut p.pb, s);
        p.b.close(&mut p.pb, l);
        p.pass(200_000);
        assert_eq!((p.a.tcp_in_use(), p.b.tcp_in_use()), (0, 0), "seed {seed}");
    }
}
