#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 回归测试: 依次构建并启动 /test/test_N, 根据 initcode 打印的结论判断是否通过
#
# 用法: scripts/regress.sh [make 参数...]
#   scripts/regress.sh                 RUST=1、FSLOG=1 (默认构建)
#   scripts/regress.sh RUST=0          不编译 Rust 模块
#   TESTS="9 15" scripts/regress.sh    只跑 test_9 和 test_15
# 环境变量:
#   TESTS    要跑的测试编号, 默认是 src/user/test 下全部的 test_N.c
#   OUT      日志目录, 默认 test-logs/regress[-参数]
#   TIMEOUT  每个测试的超时秒数, 默认 600
# 每个测试的完整输出保存在 $OUT/test_N.log, 汇总在 $OUT/summary.txt
# 全部通过 (或只有下面列出的预期失败) 时返回 0, 否则返回 1
set -u
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh

ARGS=("$@")
TESTS=${TESTS:-$(ls src/user/test/test_*.c | sed 's/.*test_\([0-9]*\)\.c/\1/' | sort -n)}
TIMEOUT=${TIMEOUT:-600}
tag=$(printf '%s' "${ARGS[*]:-}" | tr ' =' '-_')
OUT=${OUT:-test-logs/regress${tag:+-$tag}}
mkdir -p "$OUT"
summary=$OUT/summary.txt
: > "$summary"

# 预期失败: RUST=0 时 exec 使用 C 版本的 ELF 解析器, 它不做下面这几项格式检查 (见 docs/extensions/06-rust-elf.md)
# test_10 中失败的 case 编号必须恰好是这些, 才算符合预期
expected_fail() { # $1 = 测试名
    if [ "$1" = test_10 ] && [[ " ${ARGS[*]:-} " == *" RUST=0 "* ]]; then
        echo "2 3 4 5 6 16"
    fi
}

# 测试运行中需要的键盘输入
feed_input() { # $1 = 测试名
    case $1 in
        test_1)
            qemu_wait 'INPUT: ' 120 && qemu_send $'hello astra\r' ;;
        test_4)
            for i in 1 2 3 4; do
                qemu_wait "Q$i: " 120 || return
                qemu_send "answer_$(echo abcd | cut -c$i)"$'\r'
            done ;;
    esac
}

# RUST=0 时没有网络协议栈 (它是用 Rust 写的), 跳过网络测试
skip() { # $1 = 测试名
    [ "$1" = test_22 ] && [[ " ${ARGS[*]:-} " == *" RUST=0 "* ]]
}

failed=0
start_all=$SECONDS
for n in $TESTS; do
    t=test_$n
    log=$OUT/$t.log
    start=$SECONDS
    if skip $t; then
        printf '%-8s %-10s        %s\n' "$t" SKIP "no network stack with RUST=0" | tee -a "$summary"
        continue
    fi
    make clean > /dev/null 2>&1
    if ! make -j"$(nproc)" build PROG=$t "${ARGS[@]}" > "$OUT/$t.build.log" 2>&1; then
        res=BUILD-FAIL
    else
        qemu_start "$log" run PROG=$t "${ARGS[@]}"
        feed_input $t
        if qemu_wait 'test sucess|test fail|panic!' "$TIMEOUT"; then
            if grep -qa 'test sucess' "$log"; then res=PASS
            elif grep -qa 'test fail' "$log"; then res=FAIL
            else
                res=PANIC
                qemu_wait 'all cpus halted' 10   # 等调用栈打印完, 再换成函数名和行号
                scripts/backtrace.sh "$log" | sed -n '/panic! /,$p' | tee "$OUT/$t.backtrace.txt"
            fi
        else
            res=TIMEOUT
        fi
        qemu_stop
    fi
    note=
    exp=$(expected_fail $t)
    if [ "$res" = FAIL ] && [ -n "$exp" ]; then
        # 每个 [FAIL] 属于它前面最近的 "case N:"
        got=$(awk '/^case [0-9]+:/ {c = $2; sub(":", "", c)} /^\[FAIL\]/ {printf "%s ", c}' <(tr -d '\r' < "$log") | sed 's/ $//')
        if [ "$got" = "$exp" ]; then res=PASS; note="expected FAIL in case $got"
        else note="FAIL in case $got, expected $exp"; fi
    fi
    # 防止测试程序打印了[FAIL]却以0退出
    if [ "$res" = PASS ] && [ -z "$note" ] && grep -qa '^\[FAIL\]' "$log"; then
        res=FAIL; note="printed [FAIL] but exited successfully"
    fi
    [ -z "$note" ] && note=$(grep -aE 'all checks passed|checks? failed' "$log" 2>/dev/null | tail -1 | tr -d '\r')
    [ "$res" = PASS ] || failed=$((failed + 1))
    printf '%-8s %-10s %4ds  %s\n' "$t" "$res" $((SECONDS - start)) "$note" | tee -a "$summary"
done
echo "regress ${ARGS[*]:-}: $failed failed, $((SECONDS - start_all))s, logs in $OUT" | tee -a "$summary"
[ $failed -eq 0 ]
