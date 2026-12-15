#!/bin/bash
# 来源: 本项目原创。GPL v2。
# lab7/lab8 测试 (make run TEST=1~7) 的输出比对
#
# 这些测试没有"通过/失败"的结论, 只打印磁盘布局、缓冲区和 inode 的状态, 所以与保存的标准输出比对:
#   scripts/labtest.sh              运行 TEST=1~7, 与 scripts/expected/lab_N.txt 比较
#   scripts/labtest.sh --update     重新生成标准输出 (确认改动是有意的之后再用)
#   LABS="2 5" scripts/labtest.sh   只跑其中几个
# 比较之前先去掉每次运行都可能不同的内容:
#   - OpenSBI 的横幅、"cpu N is booting" (两个核谁先打印不固定)、Rust 模块的提示 (RUST=0 时没有)
#   - "elapsed: N ticks" (耗时)
#   - 缓冲区的物理地址: 与内核的大小有关, 换一个编译器版本就会变; 按第一次出现的顺序换成 P1、P2 ...,
#     这样仍然能检查"哪些缓冲区共用同一个页"
set -u
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh

UPDATE=0
[ "${1:-}" = --update ] && { UPDATE=1; shift; }
LABS=${LABS:-1 2 3 4 5 6 7}
OUT=${OUT:-test-logs/labtest}
EXP=scripts/expected
mkdir -p "$OUT" "$EXP"

normalize() {
    tr -d '\r' < "$1" | awk '
        /booting with OpenSBI/ { started = 1; next }
        !started { next }
        /^rust: / || /^elapsed: / || /QEMU: Terminated/ { next }
        {
            while (match($0, /pa = 0x[0-9a-f]+/)) {
                a = substr($0, RSTART + 5, RLENGTH - 5)
                if (a == "0x0") name = "NULL"
                else { if (!(a in id)) id[a] = "P" (++n); name = id[a] }
                $0 = substr($0, 1, RSTART - 1) "pa = " name substr($0, RSTART + RLENGTH)
            }
            print
        }' | sed -e :a -e '/^\n*$/{$d;N;ba' -e '}'   # 去掉末尾的空行
}

failed=0
for t in $LABS; do
    raw=$OUT/lab_$t.raw
    start=$SECONDS
    make clean > /dev/null 2>&1
    if ! make -j"$(nproc)" build TEST=$t "$@" > "$OUT/lab_$t.build.log" 2>&1; then
        printf 'TEST=%s  BUILD-FAIL\n' $t; failed=$((failed + 1)); continue
    fi
    qemu_start "$raw" run TEST=$t "$@"
    # 结束的标志: 标准输出的最后一行出现了同样多次 (TEST=2/3 每一轮都以 "over!" 结尾)
    # 没有标准输出 (第一次 --update) 时, 等到 "test end" 或者输出 60 秒不再变化
    if [ -f "$EXP/lab_$t.txt" ] && [ $UPDATE = 0 ]; then
        last=$(grep -v '^$' "$EXP/lab_$t.txt" | tail -1)
        want=$(grep -cxF "$last" "$EXP/lab_$t.txt")
        for ((i = 0; i < 1200 * 4; i++)); do
            [ "$(tr -d '\r' < "$raw" | grep -cxF "$last")" -ge "$want" ] && break
            grep -qa 'panic!' "$raw" && break
            sleep 0.25
        done
        sleep 1
    else
        prev=-1; quiet=0
        for ((i = 0; i < 1200; i++)); do
            grep -qa 'test end' "$raw" && { sleep 1; break; }
            size=$(stat -c %s "$raw")
            if [ "$size" = "$prev" ]; then quiet=$((quiet + 1)); else quiet=0; prev=$size; fi
            [ $quiet -ge 60 ] && break
            sleep 1
        done
    fi
    qemu_stop
    normalize "$raw" > "$OUT/lab_$t.txt"
    if [ $UPDATE = 1 ]; then
        cp "$OUT/lab_$t.txt" "$EXP/lab_$t.txt"
        printf 'TEST=%s  UPDATED   %4ds  %s lines\n' $t $((SECONDS - start)) "$(wc -l < "$EXP/lab_$t.txt")"
    elif diff -u "$EXP/lab_$t.txt" "$OUT/lab_$t.txt" > "$OUT/lab_$t.diff"; then
        printf 'TEST=%s  PASS      %4ds\n' $t $((SECONDS - start))
    else
        printf 'TEST=%s  DIFFERENT %4ds  (see %s)\n' $t $((SECONDS - start)) "$OUT/lab_$t.diff"
        head -20 "$OUT/lab_$t.diff"
        failed=$((failed + 1))
    fi
done | tee "$OUT/summary.txt"
failed=$(grep -cE 'BUILD-FAIL|DIFFERENT' "$OUT/summary.txt")
echo "labtest: $failed failed" | tee -a "$OUT/summary.txt"
[ "$failed" -eq 0 ]
