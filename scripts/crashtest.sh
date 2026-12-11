#!/bin/bash
# 断电实验 (Astra 拓展九): 在工作负载 /bin/crash 的第 N 次写盘之后"断电", 检查磁盘是否一致
#
# 用法: scripts/crashtest.sh <FSLOG=0|1> <输出目录> [N 的列表, 默认 0 到写盘总数]
#
# 对每个 N:
#   1. 生成全新的磁盘映像, 启动 (CRASH=1 构建), 在 shell 中运行 "crash N", 等内核报告断电后关掉 QEMU
#   2. 宿主机 fsck 检查断电时的磁盘 (有已提交的事务时按重放后的状态检查)
#   3. 用同一个磁盘重启 (make run-keep), 内核重放日志, 运行 "crash check" 判断每组操作是否完整
#   4. 再用 fsck 检查重启后的磁盘
# 结果写入 <输出目录>/result.txt, 每行一个 N
set -u
LOG=$1; OUT=$2; shift 2
cd "$(dirname "$0")/.." || exit 1
mkdir -p "$OUT"
FSCK=target/qemu/mkfs/fsck
IMG=target/qemu/mkfs/disk.img

# 启动 QEMU, 等 shell 出现后输入一行命令, 等到日志里出现 pattern (最多 timeout 秒) 后关掉
boot() { # $1 = make 目标  $2 = 命令  $3 = 日志  $4 = 结束标志  $5 = 超时
    local fifo; fifo=$(mktemp -u); mkfifo "$fifo"
    make -s $1 CRASH=1 FSLOG=$LOG < "$fifo" > "$3" 2>&1 &
    local mk=$!
    exec 3>"$fifo"
    for _ in $(seq 1 60); do grep -q '/ \$' "$3" && break; sleep 0.5; done
    printf '%s\r' "$2" >&3
    for _ in $(seq 1 $(($5 * 2))); do grep -qaE "$4" "$3" && break; sleep 0.5; done
    sleep 0.5
    printf '\001x' >&3; exec 3>&-
    sleep 0.5; pkill -P $mk 2>/dev/null; kill $mk 2>/dev/null; wait $mk 2>/dev/null
    rm -f "$fifo"
}

make clean >/dev/null 2>&1
make build CRASH=1 FSLOG=$LOG >/dev/null 2>&1 || { echo "build failed"; exit 1; }

# 先跑一遍不断电的, 得到写盘总数
make -s disk CRASH=1 FSLOG=$LOG >/dev/null 2>&1
boot run-keep "crash" "$OUT/full.log" "finished without crashing" 60
TOTAL=$(grep -ao 'finished without crashing, [0-9]*' "$OUT/full.log" | grep -o '[0-9]*$')
echo "FSLOG=$LOG: workload does $TOTAL disk writes" | tee "$OUT/result.txt"
LIST=${*:-$(seq 0 $((TOTAL - 1)))}

for n in $LIST; do
    make -s disk CRASH=1 FSLOG=$LOG >/dev/null 2>&1
    boot run-keep "crash $n" "$OUT/crash_$n.log" "simulated power loss|finished without crashing" 60
    groups=$(grep -ac 'group [0-9] done' "$OUT/crash_$n.log")
    f1=$($FSCK $IMG | tail -1 | grep -o 'CLEAN\|INCONSISTENT')
    $FSCK $IMG > "$OUT/fsck1_$n.txt"
    boot run-keep "crash check" "$OUT/check_$n.log" "crash-check:" 60
    logline=$(grep -a '^log:' "$OUT/check_$n.log" | head -1 | tr -d '\r')
    chk=$(grep -a 'crash-check:' "$OUT/check_$n.log" | tail -1 | sed 's/crash-check: //' | tr -d '\r')
    $FSCK $IMG > "$OUT/fsck2_$n.txt"
    f2=$(tail -1 "$OUT/fsck2_$n.txt" | grep -o 'CLEAN\|INCONSISTENT')
    echo "N=$n groups_done=$groups fsck_at_crash=$f1 | reboot: $logline | $chk | fsck_after=$f2" | tee -a "$OUT/result.txt"
done
