//! Astra 内核的 Rust 部分 (Astra 拓展)
//!
//! 构建方式: cargo 把本 crate 编译成 no_std 静态库 libastra_rs.a,
//! Makefile 再把它与 C 的目标文件一起交给 ld 链接成同一个 kernel.elf。
//! 链接之后 Rust 函数和 C 函数处在同一地址空间, 互相调用就是普通的函数调用:
//!   - C 调用 Rust: 本 crate 用 #[no_mangle] pub extern "C" fn 导出, C 侧声明见 mod.h
//!   - Rust 调用 C: 在 ffi.rs 里用 extern "C" 声明
//!
//! 约定: 只使用 core (没有堆, 不使用 alloc), panic 时交给 C 的 panic() 停机。

#![no_std]

#[macro_use]
pub mod console;
mod ffi;
mod panic;

/// 启动时由 C 的 main() 调用 (仅 boot hart, 早于其他 hart 启动)
/// 打印一行信息, 证明 C -> Rust -> C 的调用链路是通的
#[no_mangle]
pub extern "C" fn rust_init() {
    kprintln!(
        "rust: astra_rs {} linked into kernel (no_std, core only)",
        env!("CARGO_PKG_VERSION")
    );
}
