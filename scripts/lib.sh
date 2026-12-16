# 来源: 本项目原创。GPL v2。
# 测试脚本共用的函数: 在后台启动 QEMU, 等待输出中出现某个模式, 向它的串口输入
#
# 用法 (在其他脚本中 source):
#   qemu_start <日志文件> <make 目标与参数...>   启动; 之后用 qemu_wait / qemu_send 交互
#   qemu_wait <扩展正则> <超时秒数>              等到日志中出现匹配的内容; 超时返回 1
#   qemu_send <文本>                             向串口输入 (换行用 \r, 与键盘一致)
#   qemu_stop                                    发送 Ctrl-A x 退出 QEMU, 并清理进程
#
# QEMU 的串口接在标准输入/输出上 (-nographic), 这里用一个命名管道代替键盘

QEMU_LOG=
QEMU_PID=
QEMU_FIFO=

qemu_start() {
    QEMU_LOG=$1; shift
    QEMU_FIFO=$(mktemp -u "${TMPDIR:-/tmp}/astra-qemu.XXXXXX")
    mkfifo "$QEMU_FIFO"
    : > "$QEMU_LOG"
    make -s "$@" < "$QEMU_FIFO" > "$QEMU_LOG" 2>&1 &
    QEMU_PID=$!
    exec 9>"$QEMU_FIFO"   # 保持管道的写端打开, 否则 QEMU 会读到文件结束
}

qemu_wait() {
    local pattern=$1 limit=$2 i
    for ((i = 0; i < limit * 4; i++)); do
        grep -qaE "$pattern" "$QEMU_LOG" && return 0
        kill -0 "$QEMU_PID" 2>/dev/null || { grep -qaE "$pattern" "$QEMU_LOG"; return; }
        sleep 0.25
    done
    return 1
}

qemu_send() {
    printf '%s' "$1" >&9
}

qemu_stop() {
    printf '\001x' >&9 2>/dev/null
    exec 9>&-
    local i
    for ((i = 0; i < 20; i++)); do
        kill -0 "$QEMU_PID" 2>/dev/null || break
        sleep 0.1
    done
    pkill -P "$QEMU_PID" 2>/dev/null
    kill "$QEMU_PID" 2>/dev/null
    wait "$QEMU_PID" 2>/dev/null
    rm -f "$QEMU_FIFO"
}

# 找两个相邻的空闲端口, 输出第一个: make run FWD=端口 会占用它和下一个
free_ports() {
    python3 -I -c '
import socket
while True:
    a, b = socket.socket(), socket.socket()
    a.bind(("127.0.0.1", 0))
    try:
        b.bind(("127.0.0.1", a.getsockname()[1] + 1))
    except OSError:
        continue
    print(a.getsockname()[1])
    break'
}
