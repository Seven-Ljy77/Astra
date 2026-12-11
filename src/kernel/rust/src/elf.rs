// 来源: 本项目原创，拓展六（Rust ELF 解析）。GPL v2。
// 参考: 字段含义依据 System V ELF 规范与 RISC-V ELF psABI。

//! ELF 可执行文件的校验与解析 (Astra 拓展, 供 proc/exec.c 使用)
//!
//! 分工: C 负责文件 I/O 和页表 (读 inode、映射页面、拷贝段内容),
//!       Rust 只负责「看懂」文件头: 把 ELF 头和程序头表从字节里解析出来,
//!       做完所有合法性检查, 输出一张已经验证过的段表 elf_image_t。
//! 这样 exec 里最容易出错的部分 (用不可信的数字做偏移、长度、地址运算) 全部在 Rust 里完成:
//!   - 所有字段都通过带边界检查的切片读取, 越界只会得到错误码, 不会读到缓冲区外面;
//!   - 所有加法都用 checked_add, 溢出就拒绝;
//!   - 64 位的偏移/长度先检查范围再转换, 不会像 C 那样被悄悄截断成 32 位。
//!
//! 输入: 文件开头的一段字节 (C 读入的前 4KB) 和文件真实大小;
//!       程序头表必须完整地落在这段字节里 (ld 生成的程序头表紧跟在 ELF 头后面)。

use core::mem::size_of;

/// 输出的段数上限 (只统计 mem_size > 0 的 LOAD 段)
pub const ELF_MAX_SEGS: usize = 8;

/// 一个已经验证过的 LOAD 段 (与 C 的 elf_seg_t 布局一致)
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ElfSeg {
    pub va: u64,        // 段的起始虚拟地址 (页对齐)
    pub mem_size: u64,  // 段在内存中的大小
    pub off: u32,       // 段内容在文件中的偏移 (已确认 off + file_size <= 文件大小)
    pub file_size: u32, // 段内容在文件中的长度 (<= mem_size, 多出的部分是 bss, 清零)
    pub flags: u32,     // ELF 的 p_flags (R/W/X), 由 C 换算成页表权限
    pub _pad: u32,
}

/// 解析结果 (与 C 的 elf_image_t 布局一致)
#[repr(C)]
pub struct ElfImage {
    pub entry: u64,
    pub nseg: u32,
    pub _pad: u32,
    pub seg: [ElfSeg; ELF_MAX_SEGS],
}

// 与 C 侧 _Static_assert 对应: 布局不一致时编译失败
const _: () = assert!(size_of::<ElfSeg>() == 32);
const _: () = assert!(size_of::<ElfImage>() == 16 + 32 * ELF_MAX_SEGS);

/// 拒绝的原因 (返回给 C 的是负数错误码, rs_elf_strerror 可以取得说明文字)
#[derive(Clone, Copy)]
#[repr(i32)]
enum ElfError {
    TooShort = -1,
    BadMagic = -2,
    NotElf64 = -3,
    NotLittleEndian = -4,
    BadVersion = -5,
    NotExecutable = -6,
    NotRiscv = -7,
    BadPhentsize = -8,
    BadPhnum = -9,
    PhdrOutOfFile = -10,
    PhdrNotInBuffer = -11,
    FileszGtMemsz = -12,
    SegOutOfFile = -13,
    VaUnaligned = -14,
    VaOutOfRange = -15,
    SegOverlap = -16,
    TooManySegs = -17,
    NoLoadSeg = -18,
    EntryNotExec = -19,
}

impl ElfError {
    fn msg(self) -> &'static [u8] {
        // 以 '\0' 结尾, C 可以直接当字符串用
        match self {
            ElfError::TooShort => b"file too short for an ELF header\0",
            ElfError::BadMagic => b"bad magic number\0",
            ElfError::NotElf64 => b"not a 64-bit ELF\0",
            ElfError::NotLittleEndian => b"not little-endian\0",
            ElfError::BadVersion => b"bad ELF version\0",
            ElfError::NotExecutable => b"not an executable (e_type != ET_EXEC)\0",
            ElfError::NotRiscv => b"not a RISC-V binary\0",
            ElfError::BadPhentsize => b"bad program header entry size\0",
            ElfError::BadPhnum => b"bad number of program headers\0",
            ElfError::PhdrOutOfFile => b"program header table outside the file\0",
            ElfError::PhdrNotInBuffer => b"program header table not in the first page\0",
            ElfError::FileszGtMemsz => b"segment file size larger than memory size\0",
            ElfError::SegOutOfFile => b"segment data outside the file\0",
            ElfError::VaUnaligned => b"segment address not page aligned\0",
            ElfError::VaOutOfRange => b"segment address out of user range\0",
            ElfError::SegOverlap => b"segments overlap or are not sorted\0",
            ElfError::TooManySegs => b"too many loadable segments\0",
            ElfError::NoLoadSeg => b"no loadable segment\0",
            ElfError::EntryNotExec => b"entry point not in an executable segment\0",
        }
    }

    fn from_code(code: i32) -> Option<ElfError> {
        use ElfError::*;
        const ALL: [ElfError; 19] = [
            TooShort, BadMagic, NotElf64, NotLittleEndian, BadVersion, NotExecutable, NotRiscv,
            BadPhentsize, BadPhnum, PhdrOutOfFile, PhdrNotInBuffer, FileszGtMemsz, SegOutOfFile,
            VaUnaligned, VaOutOfRange, SegOverlap, TooManySegs, NoLoadSeg, EntryNotExec,
        ];
        ALL.iter().copied().find(|e| *e as i32 == code)
    }
}

// ELF 规范中的常量
const EHDR_SIZE: usize = 64;
const PHDR_SIZE: usize = 56;
const MAX_PHNUM: u64 = 64;
const ELFCLASS64: u8 = 2;
const ELFDATA2LSB: u8 = 1;
const EV_CURRENT: u32 = 1;
const ET_EXEC: u16 = 2;
const EM_RISCV: u16 = 243;
const PT_LOAD: u32 = 1;
const PF_X: u32 = 1;
const PGSIZE: u64 = 4096;

/// 带边界检查地从字节中读取小端整数: 越界返回 None, 不会读出缓冲区
fn rd<const N: usize>(b: &[u8], off: usize) -> Option<[u8; N]> {
    let end = off.checked_add(N)?;
    b.get(off..end)?.try_into().ok()
}
fn u16_at(b: &[u8], off: usize) -> Option<u16> {
    rd::<2>(b, off).map(u16::from_le_bytes)
}
fn u32_at(b: &[u8], off: usize) -> Option<u32> {
    rd::<4>(b, off).map(u32::from_le_bytes)
}
fn u64_at(b: &[u8], off: usize) -> Option<u64> {
    rd::<8>(b, off).map(u64::from_le_bytes)
}

/// 解析与校验的主体: 纯函数, 输入字节和文件大小, 输出段表
/// va_min / va_max: 用户程序段允许占据的地址范围 [va_min, va_max)
fn parse(buf: &[u8], file_size: u64, va_min: u64, va_max: u64) -> Result<ElfImage, ElfError> {
    use ElfError::*;

    // ---- ELF 头 ----
    if buf.len() < EHDR_SIZE || file_size < EHDR_SIZE as u64 {
        return Err(TooShort);
    }
    if buf[0..4] != [0x7f, b'E', b'L', b'F'] {
        return Err(BadMagic);
    }
    if buf[4] != ELFCLASS64 {
        return Err(NotElf64);
    }
    if buf[5] != ELFDATA2LSB {
        return Err(NotLittleEndian);
    }
    let e_type = u16_at(buf, 16).ok_or(TooShort)?;
    let e_machine = u16_at(buf, 18).ok_or(TooShort)?;
    let e_version = u32_at(buf, 20).ok_or(TooShort)?;
    let e_entry = u64_at(buf, 24).ok_or(TooShort)?;
    let e_phoff = u64_at(buf, 32).ok_or(TooShort)?;
    let e_phentsize = u16_at(buf, 54).ok_or(TooShort)?;
    let e_phnum = u16_at(buf, 56).ok_or(TooShort)?;

    if buf[6] as u32 != EV_CURRENT || e_version != EV_CURRENT {
        return Err(BadVersion);
    }
    if e_type != ET_EXEC {
        return Err(NotExecutable);
    }
    if e_machine != EM_RISCV {
        return Err(NotRiscv);
    }
    if e_phentsize as usize != PHDR_SIZE {
        return Err(BadPhentsize);
    }
    if e_phnum == 0 || e_phnum as u64 > MAX_PHNUM {
        return Err(BadPhnum);
    }

    // ---- 程序头表的位置: 先在 u64 里算清楚, 确认在文件内, 再确认在缓冲区内 ----
    let ph_bytes = e_phnum as u64 * PHDR_SIZE as u64; // 最多 64 * 56, 不会溢出
    let ph_end = e_phoff.checked_add(ph_bytes).ok_or(PhdrOutOfFile)?;
    if ph_end > file_size {
        return Err(PhdrOutOfFile);
    }
    if ph_end > buf.len() as u64 {
        return Err(PhdrNotInBuffer);
    }
    let ph_off = e_phoff as usize; // 已确认 <= buf.len(), 转换不会截断

    // ---- 逐个程序头 ----
    let mut img = ElfImage {
        entry: e_entry,
        nseg: 0,
        _pad: 0,
        seg: [ElfSeg { va: 0, mem_size: 0, off: 0, file_size: 0, flags: 0, _pad: 0 }; ELF_MAX_SEGS],
    };
    let mut prev_end = va_min; // 段必须按地址递增且互不重叠
    let mut n = 0usize;

    for i in 0..e_phnum as usize {
        let h = ph_off + i * PHDR_SIZE;
        let p_type = u32_at(buf, h).ok_or(PhdrNotInBuffer)?;
        if p_type != PT_LOAD {
            continue;
        }
        let p_flags = u32_at(buf, h + 4).ok_or(PhdrNotInBuffer)?;
        let p_offset = u64_at(buf, h + 8).ok_or(PhdrNotInBuffer)?;
        let p_vaddr = u64_at(buf, h + 16).ok_or(PhdrNotInBuffer)?;
        let p_filesz = u64_at(buf, h + 32).ok_or(PhdrNotInBuffer)?;
        let p_memsz = u64_at(buf, h + 40).ok_or(PhdrNotInBuffer)?;

        if p_filesz > p_memsz {
            return Err(FileszGtMemsz);
        }
        // 段内容必须完整地在文件里 (C 版没有这项检查, 读不够时会 panic)
        let data_end = p_offset.checked_add(p_filesz).ok_or(SegOutOfFile)?;
        if data_end > file_size {
            return Err(SegOutOfFile);
        }
        if p_memsz == 0 {
            continue;
        }
        if p_vaddr % PGSIZE != 0 {
            return Err(VaUnaligned);
        }
        let va_end = p_vaddr.checked_add(p_memsz).ok_or(VaOutOfRange)?;
        if p_vaddr < va_min || va_end > va_max {
            return Err(VaOutOfRange);
        }
        if p_vaddr < prev_end {
            return Err(SegOverlap);
        }
        if n == ELF_MAX_SEGS {
            return Err(TooManySegs);
        }
        // file_size 是 u32 (inode 大小), 上面已确认 data_end <= file_size, 这两个转换都不会截断
        let off = u32::try_from(p_offset).map_err(|_| SegOutOfFile)?;
        let fsz = u32::try_from(p_filesz).map_err(|_| SegOutOfFile)?;
        img.seg[n] = ElfSeg { va: p_vaddr, mem_size: p_memsz, off, file_size: fsz, flags: p_flags, _pad: 0 };
        n += 1;
        prev_end = va_end;
    }

    if n == 0 {
        return Err(NoLoadSeg);
    }
    // 入口必须落在某个可执行段里, 否则进程一回到用户态就会触发异常
    let entry_ok = img.seg[..n]
        .iter()
        .any(|s| s.flags & PF_X != 0 && e_entry >= s.va && e_entry - s.va < s.mem_size);
    if !entry_ok {
        return Err(EntryNotExec);
    }
    img.nseg = n as u32;
    Ok(img)
}

/// C 接口: 解析 ELF
///   buf/buf_len: 文件开头的字节; file_size: 文件真实大小
///   va_min/va_max: 允许的用户地址范围; out: 输出的段表
/// 成功返回 0, 失败返回负数错误码 (out 内容未定义)
#[no_mangle]
pub extern "C" fn rs_elf_parse(
    buf: *const u8,
    buf_len: u64,
    file_size: u64,
    va_min: u64,
    va_max: u64,
    out: *mut ElfImage,
) -> i32 {
    if buf.is_null() || out.is_null() {
        return ElfError::TooShort as i32;
    }
    // 安全性: C 保证 buf 指向至少 buf_len 字节的有效内存 (exec 读入的内核页),
    //         在本函数返回前不会被修改; 之后的所有访问都经过切片的边界检查
    let bytes = unsafe { core::slice::from_raw_parts(buf, buf_len as usize) };
    match parse(bytes, file_size, va_min, va_max) {
        Ok(img) => {
            // 安全性: C 保证 out 指向一个有效且对齐的 elf_image_t
            unsafe { out.write(img) };
            0
        }
        Err(e) => e as i32,
    }
}

/// C 接口: 错误码对应的说明文字 (静态字符串, 以 '\0' 结尾)
#[no_mangle]
pub extern "C" fn rs_elf_strerror(code: i32) -> *const u8 {
    match ElfError::from_code(code) {
        Some(e) => e.msg().as_ptr(),
        None => b"unknown error\0".as_ptr(),
    }
}

/// 宿主机单元测试: cargo test --target x86_64-unknown-linux-gnu
#[cfg(test)]
mod tests {
    use super::*;

    const VA_MIN: u64 = 0x1000;
    const VA_MAX: u64 = 0x1_0000_0000;

    /// 构造一个与 Astra 用户程序布局相同的最小 ELF:
    /// 代码段 off=0x1000 va=0x1000 (R X), 数据段 off=0x2000 va=0x2000 (R W, 带 bss), 文件长 0x2100
    fn sample() -> ([u8; 4096], u64) {
        let mut b = [0u8; 4096];
        b[0..4].copy_from_slice(&[0x7f, b'E', b'L', b'F']);
        b[4] = 2; b[5] = 1; b[6] = 1;
        b[16..18].copy_from_slice(&2u16.to_le_bytes());      // ET_EXEC
        b[18..20].copy_from_slice(&243u16.to_le_bytes());    // EM_RISCV
        b[20..24].copy_from_slice(&1u32.to_le_bytes());
        b[24..32].copy_from_slice(&0x1000u64.to_le_bytes()); // entry
        b[32..40].copy_from_slice(&64u64.to_le_bytes());     // phoff
        b[54..56].copy_from_slice(&56u16.to_le_bytes());
        b[56..58].copy_from_slice(&2u16.to_le_bytes());      // phnum
        let ph = |b: &mut [u8; 4096], i: usize, flags: u32, off: u64, va: u64, fsz: u64, msz: u64| {
            let h = 64 + i * 56;
            b[h..h + 4].copy_from_slice(&1u32.to_le_bytes());
            b[h + 4..h + 8].copy_from_slice(&flags.to_le_bytes());
            b[h + 8..h + 16].copy_from_slice(&off.to_le_bytes());
            b[h + 16..h + 24].copy_from_slice(&va.to_le_bytes());
            b[h + 32..h + 40].copy_from_slice(&fsz.to_le_bytes());
            b[h + 40..h + 48].copy_from_slice(&msz.to_le_bytes());
        };
        ph(&mut b, 0, 5, 0x1000, 0x1000, 0x1000, 0x1000);
        ph(&mut b, 1, 6, 0x2000, 0x2000, 0x100, 0x300);
        (b, 0x2100)
    }

    fn err(b: &[u8], fsz: u64) -> i32 {
        match parse(b, fsz, VA_MIN, VA_MAX) {
            Ok(_) => 0,
            Err(e) => e as i32,
        }
    }
    fn set64(b: &mut [u8], off: usize, v: u64) {
        b[off..off + 8].copy_from_slice(&v.to_le_bytes());
    }

    #[test]
    fn accepts_valid() {
        let (b, fsz) = sample();
        let img = parse(&b, fsz, VA_MIN, VA_MAX).ok().unwrap();
        assert_eq!(img.nseg, 2);
        assert_eq!(img.entry, 0x1000);
        assert_eq!((img.seg[1].va, img.seg[1].file_size, img.seg[1].mem_size), (0x2000, 0x100, 0x300));
    }

    #[test]
    fn rejects_header_problems() {
        let (b, fsz) = sample();
        assert_eq!(err(&b[..40], fsz), ElfError::TooShort as i32);
        let mut x = b; x[1] = b'X';
        assert_eq!(err(&x, fsz), ElfError::BadMagic as i32);
        let mut x = b; x[4] = 1;
        assert_eq!(err(&x, fsz), ElfError::NotElf64 as i32);
        let mut x = b; x[16] = 3;
        assert_eq!(err(&x, fsz), ElfError::NotExecutable as i32);
        let mut x = b; x[18] = 62; x[19] = 0;
        assert_eq!(err(&x, fsz), ElfError::NotRiscv as i32);
        let mut x = b; x[56] = 0;
        assert_eq!(err(&x, fsz), ElfError::BadPhnum as i32);
    }

    #[test]
    fn rejects_truncation_and_overflow() {
        let (b, _) = sample();
        // 文件被截断: 代码段的内容超出文件末尾
        assert_eq!(err(&b, 0x1800), ElfError::SegOutOfFile as i32);
        // phoff 超过 4GB: C 版会被截断成 64 而误接受
        let mut x = b; set64(&mut x, 32, 0x1_0000_0040);
        assert_eq!(err(&x, 0x2100), ElfError::PhdrOutOfFile as i32);
        // phoff + 表长 在 u64 上溢出
        let mut x = b; set64(&mut x, 32, u64::MAX - 10);
        assert_eq!(err(&x, 0x2100), ElfError::PhdrOutOfFile as i32);
        // 段偏移超过 4GB
        let mut x = b; set64(&mut x, 64 + 8, 0x1_0000_1000);
        assert_eq!(err(&x, 0x2100), ElfError::SegOutOfFile as i32);
        // va + memsz 溢出
        let mut x = b; set64(&mut x, 64 + 56 + 16, u64::MAX & !0xfff);
        assert_eq!(err(&x, 0x2100), ElfError::VaOutOfRange as i32);
        // filesz > memsz
        let mut x = b; set64(&mut x, 64 + 56 + 32, 0x400);
        assert_eq!(err(&x, 0x2100), ElfError::FileszGtMemsz as i32);
    }

    #[test]
    fn rejects_layout_problems() {
        let (b, fsz) = sample();
        let mut x = b; set64(&mut x, 64 + 56 + 16, 0x1000); // 数据段与代码段重叠
        assert_eq!(err(&x, fsz), ElfError::SegOverlap as i32);
        let mut x = b; set64(&mut x, 64 + 56 + 16, 0x2010);
        assert_eq!(err(&x, fsz), ElfError::VaUnaligned as i32);
        let mut x = b; set64(&mut x, 24, 0x2000); // 入口在不可执行的数据段
        assert_eq!(err(&x, fsz), ElfError::EntryNotExec as i32);
        let mut x = b; set64(&mut x, 64 + 16, 0); // 代码段放到 0 页
        assert_eq!(err(&x, fsz), ElfError::VaOutOfRange as i32);
    }
}
