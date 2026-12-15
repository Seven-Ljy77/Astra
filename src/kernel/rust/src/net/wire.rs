// 来源: 本项目原创，拓展十五（网络）。GPL v2。
// 参考: 报文格式依据 RFC 826 (ARP)、RFC 791 (IPv4)、RFC 792 (ICMP)、RFC 768 (UDP)、RFC 1071 (校验和)。

//! 报文的读写: 大端整数、校验和、以太网与 IPv4 头部

pub const ETH_HLEN: usize = 14;
pub const IP_HLEN: usize = 20;
/// 以太网上一个 IP 报文的最大长度
pub const MTU: usize = 1500;
/// 一帧的最大长度 (不含校验序列, 它由网卡处理)
pub const FRAME_MAX: usize = ETH_HLEN + MTU;

pub const ETHERTYPE_IP: u16 = 0x0800;
pub const ETHERTYPE_ARP: u16 = 0x0806;

pub const PROTO_ICMP: u8 = 1;
pub const PROTO_TCP: u8 = 6;
pub const PROTO_UDP: u8 = 17;
/// UDP 头部的长度
pub const UDP_HLEN: usize = 8;

pub const BROADCAST_MAC: [u8; 6] = [0xff; 6];
pub const BROADCAST_IP: u32 = 0xffff_ffff;

/// 读大端整数。调用者先检查过长度; 万一越界也只会 panic 并指出位置, 不会读到缓冲区外
pub fn get16(b: &[u8], off: usize) -> u16 {
    u16::from_be_bytes([b[off], b[off + 1]])
}

pub fn get32(b: &[u8], off: usize) -> u32 {
    u32::from_be_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

pub fn put16(b: &mut [u8], off: usize, v: u16) {
    b[off..off + 2].copy_from_slice(&v.to_be_bytes());
}

pub fn put32(b: &mut [u8], off: usize, v: u32) {
    b[off..off + 4].copy_from_slice(&v.to_be_bytes());
}

pub fn get_mac(b: &[u8], off: usize) -> [u8; 6] {
    [b[off], b[off + 1], b[off + 2], b[off + 3], b[off + 4], b[off + 5]]
}

/// 把一段数据累加进校验和 (16 位反码和, 尚未折叠)
pub fn sum(mut acc: u32, b: &[u8]) -> u32 {
    let mut it = b.chunks_exact(2);
    for c in &mut it {
        acc += u16::from_be_bytes([c[0], c[1]]) as u32;
    }
    if let [last] = it.remainder() {
        acc += (*last as u32) << 8;
    }
    acc
}

/// 折叠成 16 位并取反。对一个含有正确校验和的报文计算, 结果是 0
pub fn fold(mut acc: u32) -> u16 {
    while acc >> 16 != 0 {
        acc = (acc & 0xffff) + (acc >> 16);
    }
    !(acc as u16)
}

pub fn checksum(b: &[u8]) -> u16 {
    fold(sum(0, b))
}

/// UDP、TCP 的校验和: 除报文本身外, 还覆盖一个由两端地址、协议号和长度组成的伪头部
/// 对一个含有正确校验和的报文计算, 结果是 0
pub fn l4_checksum(src: u32, dst: u32, proto: u8, b: &[u8]) -> u16 {
    let mut acc = (src >> 16) + (src & 0xffff) + (dst >> 16) + (dst & 0xffff);
    acc += proto as u32 + b.len() as u32;
    fold(sum(acc, b))
}

/// 已经检查过的 IPv4 报文
pub struct Ipv4<'a> {
    /// IP 头部 (含选项): 回复 ICMP 错误时要引用它
    pub header: &'a [u8],
    pub src: u32,
    pub dst: u32,
    pub proto: u8,
    pub ttl: u8,
    pub payload: &'a [u8],
}

/// 解析 IPv4 报文: 版本、头部长度、总长度、校验和。b 的末尾可以有以太网的填充字节
/// 分片不支持 (不重组), 与错误的报文一样返回 None
pub fn parse_ipv4(b: &[u8]) -> Option<Ipv4<'_>> {
    if b.len() < IP_HLEN || b[0] >> 4 != 4 {
        return None;
    }
    let hlen = (b[0] & 0xf) as usize * 4;
    let total = get16(b, 2) as usize;
    if hlen < IP_HLEN || total < hlen || total > b.len() {
        return None;
    }
    if checksum(&b[..hlen]) != 0 {
        return None;
    }
    if get16(b, 6) & 0x3fff != 0 {
        return None; // MF 置位或者偏移不为 0
    }
    Some(Ipv4 {
        header: &b[..hlen],
        src: get32(b, 12),
        dst: get32(b, 16),
        proto: b[9],
        ttl: b[8],
        payload: &b[hlen..total],
    })
}

/// 在 b 的开头写 20 字节的 IPv4 头部 (不分片), 负载长度为 len
pub fn put_ipv4(b: &mut [u8], src: u32, dst: u32, proto: u8, ttl: u8, id: u16, len: usize) {
    b[0] = 0x45;
    b[1] = 0;
    put16(b, 2, (IP_HLEN + len) as u16);
    put16(b, 4, id);
    put16(b, 6, 0x4000); // 不允许分片
    b[8] = ttl;
    b[9] = proto;
    put16(b, 10, 0);
    put32(b, 12, src);
    put32(b, 16, dst);
    let c = checksum(&b[..IP_HLEN]);
    put16(b, 10, c);
}

pub fn put_eth(b: &mut [u8], dst: [u8; 6], src: [u8; 6], ethertype: u16) {
    b[0..6].copy_from_slice(&dst);
    b[6..12].copy_from_slice(&src);
    put16(b, 12, ethertype);
}
