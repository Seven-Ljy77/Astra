#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 内核 panic 的测试: 用 PANIC_TEST=1 构建, 在 shell 中运行 "panic N" 触发四种 panic, 检查
#   - 打印了原因和调用栈, 并且调用栈里有预期的函数
#   - 之后所有核都停下: 不再有任何输出 (触发之前, 另一个核上的进程在不停输出)
#
# 用法: scripts/panictest.sh [日志目录]       (默认 test-logs/panic), 有一项不满足就返回 1
set -u
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh
OUT=${1:-test-logs/panic}
mkdir -p "$OUT"
fails=0

check() { # $1 = 说明, 其余是命令
    local what=$1; shift
    if "$@" > /dev/null; then echo "[ ok ] $what"
    else echo "[FAIL] $what"; fails=$((fails + 1)); fi
}

make clean > /dev/null 2>&1
if ! make -j"$(nproc)" build PANIC_TEST=1 > "$OUT/build.log" 2>&1; then
    echo "build failed, see $OUT/build.log"; exit 1
fi

# 编号 | panic 的原因 | 调用栈或 sepc 中应该出现的函数
while IFS='|' read -r n reason func what; do
    log=$OUT/panic_$n.log
    qemu_start "$log" run PANIC_TEST=1
    qemu_wait '/home \$' 60 && qemu_send "panic $n"$'\r'
    qemu_wait 'all cpus halted' 30
    sleep 1
    size=$(stat -c %s "$log"); sleep 1
    size2=$(stat -c %s "$log")
    qemu_stop
    scripts/backtrace.sh "$log" > "$OUT/panic_$n.txt"
    check "$what: reason is printed once" test "$(grep -ac "panic! $reason" "$log")" = 1
    check "$what: no recursive panic" test "$(grep -ac 'panic again' "$log")" = 0
    check "$what: backtrace goes from $func to syscall" \
        sh -c "grep -a '$func' '$OUT/panic_$n.txt' && grep -aE ' (syscall|syscall\.[a-z.0-9]+) at' '$OUT/panic_$n.txt' && grep -a trap_user_handler '$OUT/panic_$n.txt'"
    check "$what: nothing is printed after the halt" \
        sh -c "[ $size = $size2 ] && ! tr -d '\r' < '$log' | sed '1,/all cpus halted/d' | grep -av 'QEMU: Terminated' | grep -a ."
done <<'LIST'
1|panic test 1|panic_test|plain panic
2|trap_kernel_handler|panic_test|bad kernel access
3|panic test 3|panic_test|panic with the print lock held
4|panic test 4|panic_test|other cpu spinning on a lock
LIST

if [ $fails -eq 0 ]; then echo "panictest: all checks passed, logs in $OUT"
else echo "panictest: $fails checks failed, logs in $OUT"; exit 1; fi
