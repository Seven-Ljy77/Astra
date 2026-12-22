#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 断电实验 (Astra 拓展九): 在工作负载 /test/crash 的第 N 次写盘之后"断电", 检查磁盘是否一致
#
# 用法: scripts/crashtest.sh <FSLOG=0|1> <输出目录> [N 的列表, 默认 0 到写盘总数]
#   环境变量 STEP=k: 不给 N 的列表时, 每隔 k 次写盘取一个断电点 (默认 1, 即全部)
#
# 对每个 N:
#   1. 生成全新的磁盘映像, 启动 (CRASH=1 构建), 在 shell 中运行 "crash N", 等内核报告断电后关掉 QEMU
#   2. 宿主机 fsck 检查断电时的磁盘 (有已提交的事务时按重放后的状态检查)
#   3. 用同一个磁盘重启 (make run-keep), 内核重放日志, 运行 "crash check" 判断每组操作是否完整
#   4. 再用 fsck 检查重启后的磁盘
# 结果写入 <输出目录>/result.txt, 每行一个 N
# FSLOG=1 时, 每个 N 都必须在重启后处于完整状态且两次 fsck 都是 CLEAN, 否则返回 1;
# FSLOG=0 只记录结果 (预期会出现不一致), 总是返回 0
set -u
LOG=$1; OUT=$2; shift 2
cd "$(dirname "$0")/.." || exit 1
mkdir -p "$OUT"
FSCK=target/qemu/mkfs/fsck
IMG=target/qemu/mkfs/disk.img

. scripts/lib.sh

# 启动 QEMU, 等 shell 出现后输入一行命令, 等到日志里出现结束标志 (最多 timeout 秒) 后关掉
boot() { # $1 = make 目标  $2 = 命令  $3 = 日志  $4 = 结束标志  $5 = 超时
    qemu_start "$3" $1 CRASH=1 FSLOG=$LOG
    qemu_wait '/home \$' 120 && qemu_send "$2"$'\r'
    qemu_wait "$4" "$5"
    sleep 0.5
    qemu_stop
}

make clean >/dev/null 2>&1
make -j"$(nproc)" build CRASH=1 FSLOG=$LOG >/dev/null 2>&1 || { echo "build failed"; exit 1; }

# 先跑一遍不断电的, 得到写盘总数
make -s disk CRASH=1 FSLOG=$LOG >/dev/null 2>&1
boot run-keep "crash" "$OUT/full.log" "finished without crashing" 180
TOTAL=$(grep -ao 'finished without crashing, [0-9]*' "$OUT/full.log" | grep -o '[0-9]*$')
echo "FSLOG=$LOG: workload does $TOTAL disk writes" | tee "$OUT/result.txt"
# 拿不到写盘总数说明工作负载没有跑完 (内核 panic、超时等): 下面会一个断电点也不取, 不能当作通过
if [ -z "$TOTAL" ] || [ "$TOTAL" -eq 0 ]; then
    echo "FSLOG=$LOG: the workload did not finish, see $OUT/full.log" | tee -a "$OUT/result.txt"
    exit 1
fi
LIST=${*:-$(seq 0 ${STEP:-1} $((TOTAL - 1)))}   # STEP=5: 每隔 5 次写盘取一个断电点

for n in $LIST; do
    make -s disk CRASH=1 FSLOG=$LOG >/dev/null 2>&1
    boot run-keep "crash $n" "$OUT/crash_$n.log" "simulated power loss|finished without crashing" 180
    groups=$(grep -ac 'group [0-9] done' "$OUT/crash_$n.log")
    f1=$($FSCK $IMG | tail -1 | grep -o 'CLEAN\|INCONSISTENT')
    $FSCK $IMG > "$OUT/fsck1_$n.txt"
    boot run-keep "crash check" "$OUT/check_$n.log" "crash-check:" 180
    logline=$(grep -a '^log:' "$OUT/check_$n.log" | head -1 | tr -d '\r')
    chk=$(grep -a 'crash-check:' "$OUT/check_$n.log" | tail -1 | sed 's/crash-check: //' | tr -d '\r')
    # 断电点之前工作负载必须真的在跑: 第一次启动就panic或超时的话, 几乎空白的磁盘也会被判为"状态0"
    if ! grep -qaE "simulated power loss|finished without crashing" "$OUT/crash_$n.log"; then
        chk="workload did not reach the crash point"
    fi
    # 已经打印 "group g done" 的组执行过sync, 不能丢: 重启后只能是状态g或g+1 (第6组删光一切, 状态回到0)
    state=$(echo "$chk" | sed -n 's/^consistent, state \([0-9]*\).*/\1/p')
    if [ -n "$state" ] && [ "$state" != $((groups % 6)) ] && [ "$state" != $(((groups + 1) % 6)) ]; then
        chk="lost a synced group (state $state after $groups groups)"
    fi
    $FSCK $IMG > "$OUT/fsck2_$n.txt"
    f2=$(tail -1 "$OUT/fsck2_$n.txt" | grep -o 'CLEAN\|INCONSISTENT')
    echo "N=$n groups_done=$groups fsck_at_crash=$f1 | reboot: $logline | $chk | fsck_after=$f2" | tee -a "$OUT/result.txt"
done

bad=$(grep '^N=' "$OUT/result.txt" | grep -vc 'fsck_at_crash=CLEAN .*| consistent, state [0-5] | fsck_after=CLEAN')
echo "FSLOG=$LOG: $bad of $(grep -c '^N=' "$OUT/result.txt") crash points left the disk inconsistent or incomplete" | tee -a "$OUT/result.txt"
[ "$LOG" = 0 ] || [ "$bad" -eq 0 ]
