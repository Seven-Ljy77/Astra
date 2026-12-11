// 来源: 本项目原创，拓展五（Rust 模块接入）。GPL v2。

//! Rust 侧的内核输出: kprint! / kprintln!
//!
//! 内核没有堆, 所以 core::fmt 的格式化结果先写进栈上的定长缓冲区,
//! 满了或结束时以 "%s" 交给 C 的 printf 输出。printf 持有 print_lk,
//! 因此一行不超过缓冲区长度的输出与 C 侧的输出一样是原子的。

use core::fmt::{self, Write};

use crate::ffi;

/// 缓冲区大小 (最后一个字节留给 '\0')
const BUF_SIZE: usize = 256;

/// 定长行缓冲: 实现 fmt::Write, 写满时自动交给 C 输出
pub struct LineBuf {
    buf: [u8; BUF_SIZE],
    len: usize,
}

impl LineBuf {
    pub const fn new() -> Self {
        LineBuf { buf: [0; BUF_SIZE], len: 0 }
    }

    /// 以 C 字符串的形式取出当前内容 (保证以 '\0' 结尾), 然后清空
    fn take_cstr(&mut self) -> *const u8 {
        self.buf[self.len] = 0;
        self.len = 0;
        self.buf.as_ptr()
    }

    /// 把缓冲区里已有的内容交给 C 的 printf
    pub fn flush(&mut self) {
        if self.len == 0 {
            return;
        }
        let s = self.take_cstr();
        // 安全性: s 指向本缓冲区, 以 '\0' 结尾; 格式串是静态的 "%s"
        unsafe { ffi::printf(b"%s\0".as_ptr(), s) };
    }

    /// 取出内容作为 C 字符串, 供 panic 等一次性使用 (超长部分已被丢弃)
    pub fn as_cstr(&mut self) -> *const u8 {
        self.take_cstr()
    }
}

impl Write for LineBuf {
    fn write_str(&mut self, s: &str) -> fmt::Result {
        for &b in s.as_bytes() {
            // '\0' 会截断 C 字符串, 换成 '?'
            let b = if b == 0 { b'?' } else { b };
            if self.len == BUF_SIZE - 1 {
                self.flush();
            }
            self.buf[self.len] = b;
            self.len += 1;
        }
        Ok(())
    }
}

/// kprint! 的实现函数
pub fn print(args: fmt::Arguments) {
    let mut line = LineBuf::new();
    let _ = line.write_fmt(args);
    line.flush();
}

/// 与 C 的 printf 输出到同一个串口, 支持 Rust 的 {} 格式化
#[macro_export]
macro_rules! kprint {
    ($($arg:tt)*) => {
        $crate::console::print(format_args!($($arg)*))
    };
}

/// kprint! 加换行
#[macro_export]
macro_rules! kprintln {
    () => {
        $crate::kprint!("\n")
    };
    ($($arg:tt)*) => {
        $crate::console::print(format_args!("{}\n", format_args!($($arg)*)))
    };
}
