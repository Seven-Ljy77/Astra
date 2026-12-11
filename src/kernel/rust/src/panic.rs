// 来源: 本项目原创，拓展五（Rust 模块接入）。GPL v2。

//! Rust 的 panic 处理
//!
//! 内核里没有栈展开, Rust 代码中的越界访问、unwrap 失败、算术溢出 (debug 构建) 等
//! 都会走到这里: 把「文件:行号: 信息」格式化后交给 C 的 panic(), 与 C 侧的
//! assert 失败表现一致 (打印 "panic! ..." 后停机)。

use core::fmt::Write;
use core::panic::PanicInfo;

use crate::console::LineBuf;
use crate::ffi;

#[panic_handler]
fn panic(info: &PanicInfo) -> ! {
    // 用栈上的缓冲区: 两个核同时 panic 时互不干扰
    let mut msg = LineBuf::new();
    let _ = write!(msg, "rust: ");
    if let Some(loc) = info.location() {
        let _ = write!(msg, "{}:{}: ", loc.file(), loc.line());
    }
    let _ = write!(msg, "{}", info.message());
    // 安全性: as_cstr 返回的指针以 '\0' 结尾, 且 c_panic 不会返回, msg 一直有效
    unsafe { ffi::c_panic(msg.as_cstr()) }
}
