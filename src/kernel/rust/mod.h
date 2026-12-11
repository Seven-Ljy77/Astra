/*
 * 来源: 本项目原创，拓展五（Rust 模块接入）。GPL v2。
 */
#pragma once

/*
    Rust 模块导出给 C 的函数 (Astra 拓展)
    实现在 src/kernel/rust/src/ 下的 .rs 文件, 以 #[no_mangle] extern "C" 导出
    只有 RUST=1 (默认) 构建时这些符号才存在, 调用处需要用 #ifdef ASTRA_RUST 包住
*/

#ifdef ASTRA_RUST

// 启动时由boot hart调用, 打印Rust模块已接入的信息
void rust_init(void);

/*
    ELF 解析 (elf.rs): exec 读入文件开头的字节, 由 Rust 完成全部校验并输出段表
    结构体布局必须与 elf.rs 中的 ElfSeg / ElfImage 一致 (两边都有大小断言)
*/
#define ELF_MAX_SEGS 8

typedef struct elf_seg {
    uint64 va;          // 段的起始虚拟地址 (页对齐)
    uint64 mem_size;    // 段在内存中的大小
    uint32 off;         // 段内容在文件中的偏移 (已确认 off + file_size <= 文件大小)
    uint32 file_size;   // 段内容在文件中的长度 (<= mem_size, 其余部分清零)
    uint32 flags;       // ELF的p_flags (ELF_PROG_FLAG_READ/WRITE/EXEC)
    uint32 _pad;
} elf_seg_t;

typedef struct elf_image {
    uint64 entry;                   // 入口地址 (已确认落在某个可执行段内)
    uint32 nseg;                    // 有效的段数
    uint32 _pad;
    elf_seg_t seg[ELF_MAX_SEGS];    // 按地址递增、互不重叠
} elf_image_t;

_Static_assert(sizeof(elf_seg_t) == 32, "elf_seg_t layout must match elf.rs");
_Static_assert(sizeof(elf_image_t) == 16 + 32 * ELF_MAX_SEGS, "elf_image_t layout must match elf.rs");

// 成功返回0, 失败返回负数错误码; buf是文件开头的buf_len个字节, 段地址必须在[va_min, va_max)内
int rs_elf_parse(const uint8 *buf, uint64 buf_len, uint64 file_size,
                 uint64 va_min, uint64 va_max, elf_image_t *out);
// 错误码对应的说明文字
const char *rs_elf_strerror(int code);

#endif
