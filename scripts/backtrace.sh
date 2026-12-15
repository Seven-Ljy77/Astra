#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 把内核 panic 打印的地址换成函数名和行号
#
# 用法: scripts/backtrace.sh < 日志      或者  scripts/backtrace.sh 日志文件
#   ELF=... 指定内核 (默认 target/qemu/kernel/kernel-qemu.elf, 必须与产生日志的是同一次构建)
# 处理 "backtrace" 之后的返回地址, 以及内核异常信息中的 "sepc = 0x8..."
set -u
ELF=${ELF:-$(dirname "$0")/../target/qemu/kernel/kernel-qemu.elf}
A2L=$(command -v riscv64-linux-gnu-addr2line || command -v riscv64-unknown-elf-addr2line) || {
    echo "riscv64 addr2line not found" >&2; exit 1; }

resolve() { # $1 = 十六进制地址
    "$A2L" -f -p -e "$ELF" "$1" | sed "s|$PWD/||"
}

tr -d '\r' < "${1:-/dev/stdin}" | while IFS= read -r line; do
    if [[ $line =~ ^\ \ (0x[0-9a-f]{16})$ ]]; then
        # 返回地址是 call 的下一条指令, 减 1 才落在调用所在的那一行
        addr=${BASH_REMATCH[1]}
        echo "  $addr  $(resolve "$(printf '0x%x' $((addr - 1)))")"
    elif [[ $line =~ sepc\ =\ (0x8[0-9a-f]{7}), ]]; then
        echo "$line"
        echo "  at $(resolve "${BASH_REMATCH[1]}")"
    else
        echo "$line"
    fi
done
