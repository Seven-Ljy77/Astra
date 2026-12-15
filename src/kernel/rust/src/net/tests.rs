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
    assert_eq!(s.recv_from(k, &mut buf, &mut from), Err(NetErr::Again));
    // 别人的应答 (标识符不同) 不会交给它
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &icmp(0, id + 1, 7, b"payload")));
    assert!(phy.woken.is_empty());
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &icmp(0, id, 7, b"payload")));
    assert_eq!(phy.woken, [k]);
    assert_eq!(s.recv_from(k, &mut buf, &mut from), Ok(15));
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
    assert_eq!(s.recv_from(k, &mut buf, &mut from), Ok(9));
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
    assert!(s.recv_from(k, &mut buf, &mut from).is_ok());
    assert_eq!((buf[0], from.ip), (3, GW));
    // 引用的内容不完整: 丢弃
    for n in 0..28 {
        let err = icmp(3, 0, 0, &orig[ETH_HLEN..ETH_HLEN + n]);
        s.input(&mut phy, &ip_frame(GW, ME, PROTO_ICMP, &err));
    }
    assert_eq!(s.recv_from(k, &mut buf, &mut from), Err(NetErr::Again));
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
    assert_eq!(s.recv_from(b, &mut buf, &mut from), Ok(9));
    let mut n = 0;
    while s.recv_from(a, &mut buf, &mut from).is_ok() {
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
        s.socks.close(k);
    }
    for _ in 0..16 {
        s.send_to(&mut phy, b, &icmp(8, 0, 2, b"b"), to(LOCALHOST)).unwrap();
    }
    drain(&mut s, &mut phy);
    for _ in 0..16 {
        assert!(s.recv_from(b, &mut buf, &mut from).is_ok());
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
    s.socks.close(k);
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
        assert_eq!(s.recv_from(a, &mut buf, &mut from), Ok(n));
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
        assert_eq!(s.recv_from(a, &mut buf, &mut from), Err(NetErr::Again), "bit {bit}");
    }
    for n in 0..d.len() {
        s.input(&mut phy, &ip_frame(GW, ME, PROTO_UDP, &d[..n]));
        assert_eq!(s.recv_from(a, &mut buf, &mut from), Err(NetErr::Again));
    }
    // 没有计算校验和的报文是合法的; 末尾多余的字节忽略
    let mut x = d.clone();
    put16(&mut x, 6, 0);
    x.extend_from_slice(b"padding");
    s.input(&mut phy, &ip_frame(GW, ME, PROTO_UDP, &x));
    assert_eq!(s.recv_from(a, &mut buf, &mut from), Ok(5));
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
    assert_eq!(s.recv_from(a, &mut [0; 10], &mut from), Err(NetErr::Refused));
    assert_eq!(s.recv_from(a, &mut [0; 10], &mut from), Err(NetErr::Again)); // 只报告一次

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
