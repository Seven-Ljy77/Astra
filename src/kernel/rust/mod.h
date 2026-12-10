#pragma once

/*
    Rust 模块导出给 C 的函数 (Astra 拓展)
    实现在 src/kernel/rust/src/ 下的 .rs 文件, 以 #[no_mangle] extern "C" 导出
    只有 RUST=1 (默认) 构建时这些符号才存在, 调用处需要用 #ifdef ASTRA_RUST 包住
*/

#ifdef ASTRA_RUST

// 启动时由boot hart调用, 打印Rust模块已接入的信息
void rust_init(void);

#endif
