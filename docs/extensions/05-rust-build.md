> [← 上一章](04-proc-mgmt.md) · [文档索引](../README.md) · [下一章 →](06-rust-elf.md)

# 5 Rust 模块（一）：构建接入

## 5.1 目标与方式

Astra 的主体仍然是 C，Rust 用来编写边界清晰的模块。本节是第一步：把 Rust 接入内核构建，打通 C 与 Rust 的双向调用、输出和 panic，后续的 Rust 模块都建立在它上面。

接入方式是**静态链接进同一个内核**，不是单独的程序：

```
src/kernel/**/*.c, *.S ──gcc──► *.o ───────────┐
                                                ├──ld──► kernel-qemu.elf（QEMU -kernel 直接加载）
src/kernel/rust/       ──cargo──► libastra_rs.a ┘
```

- Rust 部分是一个 `no_std` 的 crate，编译产物是静态库 `libastra_rs.a`（一组目标文件），作用和 gcc 编出的 `.o` 一样。
- `ld` 把 C 的目标文件和这个静态库链接成一个 kernel.elf。链接之后，Rust 函数和 C 函数处在同一个地址空间，互相调用就是普通的函数调用，没有额外开销。
- 内核的加载方式不变，和磁盘映像无关（磁盘映像里放的是 `/bin`、`/test` 下的用户程序）。

## 5.2 构建流程

`make` 在链接内核之前执行：

```bash
cd src/kernel/rust && cargo build --release --target riscv64gc-unknown-none-elf --target-dir <仓库>/target/qemu/rust
```

- cargo 每次都会被调用，由它自己判断源码是否变化；没有变化时几乎不耗时。产物放在 `target/` 下，`make clean` 会一并清理。
- `rust-toolchain.toml` 指定 stable 工具链和 `riscv64gc-unknown-none-elf` 目标，装有 rustup 的机器会自动补装这个目标。
- 非交互 shell 的 `PATH` 里可能没有 `~/.cargo/bin`，Makefile 找不到 `cargo` 时会退回 `$(HOME)/.cargo/bin/cargo`，也可以用 `make CARGO=...` 指定。
- `make run RUST=0`：不编译 Rust，也不定义 `ASTRA_RUST`，内核完全由 C 构成，供没有 Rust 工具链的环境使用。和其他对照开关一样，切换前要 `make clean`。

为了让两种语言编出的代码能链接在一起，Rust 的编译参数（`src/kernel/rust/.cargo/config.toml`）和 C 一一对应：

| C（`common.mk`） | Rust | 含义 |
| --- | --- | --- |
| `-march=rv64gc -mabi=lp64d` | 目标 `riscv64gc-unknown-none-elf` | 指令集与调用约定（双精度浮点 ABI）一致，否则 `ld` 拒绝链接 |
| `-mcmodel=medany` | `-C code-model=medium` | 内核位于 `0x80200000`，地址用 PC 相对方式生成 |
| `-fno-omit-frame-pointer` | `-C force-frame-pointers=yes` | 保留帧指针，方便 gdb 回溯 |
| `-ffreestanding -nostdlib` | `#![no_std]`，只用 `core` | 不依赖操作系统和 C 库 |
| — | `panic = "abort"` | 内核没有栈展开机制 |

**`--gc-sections`**：Rust 的 `core` 库是预编译的，按函数分节。直接链接时，被引用到的目标文件会整体进入内核，其中包括浮点数格式化、解析等用不到的代码（还有 22KB 的 `.eh_frame` 栈展开表）。内核链接加上 `--gc-sections` 后，没有被引用的节都会被丢弃。实测内核的 text 段（`riscv64-linux-gnu-size`）如下：

| 构建 | text（字节） |
| --- | --- |
| RUST=1，不加 `--gc-sections` | 236332 |
| RUST=1，加 `--gc-sections` | 59675 |
| RUST=0，加 `--gc-sections` | 55379 |

也就是说，本章完成时的 Rust 部分（含用到的 `core::fmt`）只让内核增大约 4.3KB；之后加入的 ELF 解析和网络协议栈不在这组数据里。对 C 部分，`--gc-sections` 只丢掉了 QEMU 下没有被引用的 `sdio.c`（VisionFive2 的 SD 卡驱动）。

## 5.3 C 与 Rust 之间的约定

- **C 调用 Rust**：Rust 用 `#[no_mangle] pub extern "C" fn` 导出函数，C 侧的声明集中在 `src/kernel/rust/mod.h`，并用 `#ifdef ASTRA_RUST` 包住，保证 `RUST=0` 时仍能编译。
- **Rust 调用 C**：在 `src/kernel/rust/src/ffi.rs` 里用 `extern "C"` 声明，签名必须与 C 的头文件一致。这些调用都是 `unsafe` 的，因为编译器无法检查 C 一侧的约定；`unsafe` 只出现在这些边界上，每处都注明了为什么安全。
- **不使用堆**：只用 `core`，不用 `alloc`，需要缓冲区时用栈上的定长数组。
- **不使用浮点**：陷入内核时不保存浮点寄存器，里面一直是用户进程的值（见 [architecture.md 第 5.1 节](../architecture.md#51-浮点现场)），所以 C 和 Rust 的内核代码都不能使用浮点运算。用 `--gc-sections` 链接后，内核中只有 `proc/fpu.S` 的 `fpu_store` 和 `fpu_load` 含有浮点指令，它们负责保存和恢复用户的浮点寄存器（用 `objdump` 检查）。
- **`memset` / `memmove` 改为标准签名**：Rust 编译出的代码会按标准 C 的签名调用 `memset(void *, int, size_t)` 和 `memmove(void *, const void *, size_t)`，并把内核自己的实现链接进来。原来 Astra 的版本是 `void memset(void *, uint8, uint32)`，长度只有 32 位，也没有返回值。现在改成 `void *memset(void *, int, unsigned long)` 和 `void *memmove(void *, const void *, unsigned long)`，实现逻辑不变，C 侧原有的调用不用改。

## 5.4 输出与 panic

- **`kprint!` / `kprintln!`**（`console.rs`）：支持 Rust 的 `{}` 格式化。格式化结果先写进栈上 256 字节的行缓冲 `LineBuf`，写满或结束时以 `printf("%s", buf)` 交给 C 输出。C 的 `printf` 持有 `print_lk`，所以不超过缓冲区长度的一行输出和 C 侧一样是原子的，不会被另一个核的输出打断。
- **panic**（`panic.rs`）：Rust 代码里的数组越界、`unwrap` 失败等都会进入 `#[panic_handler]`。它把「文件:行号: 信息」格式化到栈上的缓冲区，然后调用 C 的 `panic()`，表现与 C 侧 `assert` 失败一致：打印 `panic! ...` 后停机。缓冲区放在栈上，两个核同时 panic 时互不干扰。

启动时，boot hart 在 `print_init()` 之后调用 Rust 导出的 `rust_init()`，打印一行信息，证明 C → Rust → C 的调用链路是通的。

## 5.5 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/rust/Cargo.toml` | crate 配置：静态库、`panic = "abort"`、保留调试信息 |
| `src/kernel/rust/.cargo/config.toml` | 目标平台与编译参数 |
| `src/kernel/rust/rust-toolchain.toml` | 工具链版本与目标 |
| `src/kernel/rust/src/lib.rs` | crate 入口，导出 `rust_init` |
| `src/kernel/rust/src/ffi.rs` | Rust 调用的 C 函数声明 |
| `src/kernel/rust/src/console.rs` | `LineBuf`、`kprint!`、`kprintln!` |
| `src/kernel/rust/src/panic.rs` | panic 处理 |
| `src/kernel/rust/mod.h` | C 侧对 Rust 导出函数的声明 |
| `src/kernel/main.c` | 启动时调用 `rust_init()` |
| `src/kernel/lib/utils.c` | `memset` / `memmove` 改为标准签名 |
| `Makefile`、`mk/options.mk` | cargo 构建、内核链接加 `--gc-sections`；`RUST` 开关、`CARGO` 路径 |

## 5.6 测试

**启动**（`make run`）：OpenSBI 之后的输出为

```
cpu 0 is booting with OpenSBI!
rust: astra_rs 0.1.0 linked into kernel (no_std, core only)
cpu 1 is booting with OpenSBI!
```

随后进入 `/bin/sh`，`echo`、`ls /bin` 正常。

**panic 路径**：临时在 `rust_init` 里加入一次越界访问（`[1u8; 4]` 用 `black_box(7)` 作下标，避免被编译期检查出来），启动输出为

```
rust: astra_rs 0.1.0 linked into kernel (no_std, core only)
panic! rust: src/lib.rs:28: index out of bounds: the len is 4 but the index is 7
```

越界被 Rust 的边界检查拦下，经 C 的 `panic()` 停机，没有发生越界读写。验证后已删除这段临时代码。

**完整回归**：`RUST=1`（默认）和 `RUST=0` 各跑一轮，每项都先 `make clean` 再构建运行，用脚本通过管道发送键盘输入（test_1 输入 `abc`，test_4 依次回答 4 个问题）。结果如下：

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9 | 全部输出 `test sucess`，无 FAIL | 全部输出 `test sucess`，无 FAIL |
| `TEST=1`（lab7） | 输出 `hello, world!` | 输出 `hello, world!` |
| `TEST=4`（lab8） | 输出 `test end` | 输出 `test end` |
| 启动时的 `rust:` 行 | 每项都出现 1 次 | 不出现 |


## 5.7 限制

- 本节只是基础设施，Rust 承担的内核功能见后续章节。
- 评测环境需要 Rust 工具链和 `riscv64gc-unknown-none-elf` 目标才能编译默认配置；没有时可以用 `RUST=0`。
- Rust 调用 C 的函数签名靠手写保持一致，没有用 bindgen 自动生成。

---

> [← 上一章](04-proc-mgmt.md) · [文档索引](../README.md) · [下一章 →](06-rust-elf.md)
