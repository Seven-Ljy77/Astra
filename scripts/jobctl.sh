#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 作业控制的按键测试 (拓展十一): 启动 shell, 用命名管道模拟键盘输入 Ctrl-Z、jobs、ps、bg、fg、Ctrl-C,
# 检查 shell 与内核的输出; 另外检查 Tab 补全命令名
#
# 用法: scripts/jobctl.sh [日志文件]       (默认 test-logs/jobctl.log)
# 有一项不满足就返回 1
#
# 等待用 "输出中某个模式出现了至少 N 次", 因为日志从头开始累积, 同样的文字会出现多次;
# 启动前台命令之后固定等 2 秒再按 Ctrl-Z: 输出中没有"已经开始运行"的标志, 太早按下时
# 控制台的前台还是 shell 自己 (它忽略 SIGTSTP)

cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh

LOG=${1:-test-logs/jobctl.log}
mkdir -p "$(dirname "$LOG")"
fails=0

# expect <扩展正则> <至少出现的次数> <说明>
expect() {
    local pattern=$1 count=$2 what=$3 i
    for ((i = 0; i < 60; i++)); do
        if [ "$(tr -d '\r' < "$LOG" | grep -caE "$pattern")" -ge "$count" ]; then
            echo "[ ok ] $what"
            return 0
        fi
        sleep 0.25
    done
    echo "[FAIL] $what"
    fails=$((fails + 1))
    return 1
}


make clean > /dev/null 2>&1
if ! make -j"$(nproc)" build > "$LOG.build" 2>&1; then
    echo "build failed, see $LOG.build"
    exit 1
fi
qemu_start "$LOG" run
if ! qemu_wait '/home \$' 60; then
    echo "[FAIL] shell prompt did not appear"
    qemu_stop
    exit 1
fi

# Tab 补全命令名时不列出目录: /test/pytest 不算候选, 所以 pyt 能唯一补全为 python
qemu_send $'pyt\t-V\r'
expect '^Python 3\.10' 1 "Tab completes a command name, ignoring directories"

C_Z=$'\x1a'; C_C=$'\x03'; C_D=$'\x04'

qemu_send $'sleep 50\r'; sleep 2
qemu_send "$C_Z"
expect '\[1\]\+ +Stopped +sleep 50' 1 "Ctrl-Z stops the foreground job"
qemu_send $'jobs\r'
expect '\[1\]\+ +Stopped +sleep 50' 2 "jobs lists it as Stopped"
qemu_send $'ps\r'
expect ' T +[0-9]+ +[0-9.]+ +[0-9]+ sleep' 1 "ps shows state T"
qemu_send $'bg\r'
expect '\[1\]\+ sleep 50 &' 1 "bg continues it in the background"
qemu_send $'jobs\r'
expect '\[1\]\+ +Running +sleep 50' 1 "jobs lists it as Running"
qemu_send $'fg\r'; sleep 2
qemu_send "$C_C"
expect '\^C' 1 "fg brings it back, Ctrl-C ends it"

qemu_send $'cat\r'; sleep 2
qemu_send "$C_Z"
expect '\[1\]\+ +Stopped +cat' 1 "Ctrl-Z stops cat"
qemu_send $'bg\r'
expect '\[1\]\+ cat &' 1 "bg cat"
sleep 2
qemu_send $'jobs\r'
expect '\[1\]\+ +Stopped +cat' 2 "cat reading the console in the background is stopped by SIGTTIN"
qemu_send $'fg\r'; sleep 2
qemu_send $'hello job control\r'
expect 'hello job control' 2 "after fg cat reads the console again (echo + output)"
qemu_send "$C_D"
sleep 1

qemu_send $'sleep 100\r'; sleep 2
qemu_send "$C_Z"
expect '\[1\]\+ +Stopped +sleep 100' 1 "Ctrl-Z stops sleep 100"
qemu_send $'exit\r'
expect 'There are stopped jobs' 1 "first exit warns about stopped jobs"
qemu_send $'exit\r'
expect 'test sucess' 1 "second exit leaves the shell"

qemu_stop
if [ $fails -eq 0 ]; then
    echo "jobctl  : all checks passed, log in $LOG"
else
    echo "jobctl  : $fails checks failed, log in $LOG"
    exit 1
fi
