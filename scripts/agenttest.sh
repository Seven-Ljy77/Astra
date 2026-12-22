#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 编程助手 astracode 的测试: astracode (在 QEMU 里) -> 代理 tools/astracode_proxy.py -> 假的模型服务 agent_mock.py
# 不需要密钥, 不需要联网, 也不读取用户自己的 astracode.conf。用法: scripts/agenttest.sh [make 参数...]; 需要 python3
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh
mkdir -p test-logs
log=test-logs/agenttest.log
tmp=$(mktemp -d)
pids=()
trap 'kill "${pids[@]}" 2>/dev/null; rm -rf "$tmp"' EXIT
fails=0
bad_run=0

# 输入一段文字, 等到之后的输出 (去掉颜色和换行, 连续的空格算一个) 中出现期望的内容; 只看新的输出, 相同的文字可以多次检查
seen=0
type_text() { seen=$(stat -c %s "$log"); qemu_send "$1"; }
plain() { tail -c +$((seen + 1)) "$log" | sed 's/\x1b\[[0-9;?]*[A-Za-z]//g' | tr -d '\r\n' | tr -s ' '; }
expect() { # $1 = 说明, $2 = 期望的扩展正则, $3 = 超时秒数
    local i
    for ((i = 0; i < ${3:-10} * 5; i++)); do
        if plain | grep -qaE "$2"; then echo "[ ok ] $1"; bad_run=0; return; fi
        sleep 0.2
    done
    echo "[FAIL] $1"; fails=$((fails + 1))
    # 对话是连续的, 连续失败说明后面的也没有意义
    if [ $((bad_run += 1)) = 3 ]; then echo "agenttest : stopped after 3 failures in a row, log in $log"; qemu_stop; exit 1; fi
}
absent() { # 到现在为止没有出现
    if plain | grep -qaE "$2"; then echo "[FAIL] $1"; fails=$((fails + 1)); else echo "[ ok ] $1"; fi
}
ask() { type_text "$1"$'\r'; }
wait_port() { for _ in $(seq 50); do grep -qE "$2" "$1" && break; sleep 0.1; done; sed -nE "s/.*$2.*/\1/p" "$1" | head -1; }

python3 -I scripts/agent_mock.py > "$tmp/mock" 2>&1 & pids+=($!)
python3 -I tools/astracode_proxy.py -p 0 > "$tmp/proxy" 2>&1 & pids+=($!)
mock=$(wait_port "$tmp/mock" 'port ([0-9]+)')
proxy=$(wait_port "$tmp/proxy" '127\.0\.0\.1:([0-9]+)')
printf '# test\nBASE_URL = "http://127.0.0.1:%s/v1/"\nAPI_KEY=test-key-123\nMODEL=mock-model\nPROXY=http://10.0.2.2:%s\n' \
    "$mock" "$proxy" > "$tmp/astracode.conf"

make clean > /dev/null
make -j"$(nproc)" build ASTRACODE_CONF="$tmp/astracode.conf" "$@" > test-logs/agenttest.build.log 2>&1 || { echo "BUILD-FAIL"; exit 1; }
qemu_start $log run PROG=sh ASTRACODE_CONF="$tmp/astracode.conf" "$@"
qemu_wait '/home \$ ' 60 || { echo "[FAIL] no shell prompt"; qemu_stop; exit 1; }

ask 'astracode'
expect "the start page" 'astracode.*mock-model.*/home.*/help'
ask 'hello'
expect "a question and an answer" 'ECHO<hello> users=1.*Title.*• 粗体 and code.*int x;'
expect "the token count" '1002 tokens'
ask $'你好吗\x7f世界'
expect "Chinese input, Backspace removes one character" 'ECHO<你好世界> users=2'
ask $'ac\x1b[Db\x1b[Fd'
expect "arrow keys move the cursor" 'ECHO<abcd> users=3'

ask 'build it'
expect "a file is shown before it is written" '\+ #include <stdio.h>.*Create this file\?'
type_text y
expect "a command is shown before it runs" 'saved.*\$ gcc t.c -o t && ./t.*Run this command\?'
type_text y
expect "compile and run: output and exit code" 'BUILD<ok\|sum=42~\[exit code 3\]>' 40
ask 'edit it'
expect "a change is shown as a diff" '\- 6 \* 7 *\+ 6 \* 8 *Make this change\?'
type_text y
expect "the file was changed" 'EDIT<.*"sum=%d.n", 6 \* 8\);'
ask 'twice'
expect "an ambiguous edit is refused" 'TWICE<error: old_text occurs more than once'
ask 'both'
expect "two calls in one answer" 'BOTH<.*hello\.c [0-9]+~.*\|error: no such file>'

ask 'no'
expect "ask again" 'Create this file\?'
type_text n
expect "n: the file is not written" 'declined.*NO<The user declined this'
absent "the refused file does not exist" 'NO<.*no\.txt'
ask 'stop'
expect "the first of two commands" 'Run this command\?'
type_text $'\x1b'
expect "Esc stops the turn" 'stopped.*interrupted.*tokens'
absent "the second command is not asked" 'echo b'
ask 'again'
expect "the conversation can go on" 'ECHO<again>'

ask '/mode'
expect "the mode is ask at first" 'ask mode: press y.*ask mode · /help'
ask '/mode auto'
expect "/mode auto" 'auto mode: .*without asking.*auto mode · /help'
ask 'auto'
expect "auto mode: write, compile and run without y" '#include.*saved.*\$ gcc auto.c.*AUTO<ok\|sum=42~\[exit code 3\]>' 40
absent "it did not ask" 'this file\?|this command\?'
ask 'autostop'
expect "auto mode: a command is running" 'Running'
type_text $'\x03'
expect "auto mode: Ctrl-C stops the turn" 'interrupted by the user.*tokens'
absent "auto mode: the next command does not run" 'echo later'
ask '/mode fast'
expect "an unknown mode is refused" 'usage: /mode.*auto mode · /help'
ask '/mode ask'
expect "/mode ask" 'ask mode: press y.*ask mode · /help'
ask 'wait'
expect "a long command" 'Run this command\?'
type_text y
expect "it is running" 'Running'
type_text $'\x03'
expect "Ctrl-C interrupts the command" 'interrupted by the user.*tokens'
ask 'limit'
expect "a command with a time limit" 'Run this command\?'
type_text y
expect "the time limit ends it" 'LIMIT<\[timed out\]>'
ask 'late'
expect "ask before the first command" 'Run this command\?'
type_text y
expect "it is running" 'Running'
qemu_send y     # 运行期间多按了一次 y, 不能算作同意下一条
expect "ask before the second command" 'echo ran.*Run this command\?'
type_text n
expect "an early y does not approve the next command" 'declined.*LATE<'
ask 'ctrlz'
expect "two commands" 'Run this command\?'
type_text y
expect "the first is running" 'Running'
type_text $'\x1a'; sleep 1
absent "Ctrl-Z does not stop it" 'Stopped|next'
type_text $'\x03'
expect "Ctrl-C does" 'interrupted by the user.*tokens'
ask 'nested'
expect "a script run by sh" 'Run this command\?'
type_text y
expect "the time limit also ends the script" 'NESTED<\[timed out\]>'
ask 'back'
expect "a background process" 'Run this command\?'
type_text y
expect "the command ends without waiting for it, standard input is empty" 'BACK<.*started~\[exit code 0\]>'
ask 'long'
expect "a long output" 'Run this command\?'
type_text y
expect "it is shortened" '… \+[0-9]+ lines.*LONG<2[0-9]{4}>'
ask 'device'
expect "devices, binary files and long names are refused" 'DEVICE<error: this is not a regular file\|error: this is a binary file\|error: a file name is longer'
ask 'badargs'
expect "bad arguments and unknown tools" 'BADARGS<error: the arguments are not valid JSON, or too long\|error: unknown tool>'
ask 'spoof'
expect "control characters in a command are visible" '\$ echo hidden\?\[2K\?echo safe'
type_text n
expect "and in an answer" 'SPOOF<\?\[31m>'

ask 'deny'
expect "an error of the service" 'answered 401:.*Authentication Fails'
ask 'slow'
expect "waiting" 'Thinking… \([1-9]s'
type_text $'\x1b'
expect "Esc interrupts the request" 'interrupted.*tokens' 5
ask '/clear'
expect "/clear" 'coding assistant.* 0 tokens'
ask 'fresh'
expect "the old conversation is gone" 'ECHO<fresh> users=1'
# BASE_URL 写错时要说明原因; 正文较长, 代理必须读完再回答
if python3 -I - "$proxy" <<'P'
import http.client, sys
c = http.client.HTTPConnection("127.0.0.1", int(sys.argv[1]), timeout=10)
c.request("POST", "/chat/completions", b"x" * 3000000, {"X-Base-URL": "api.example.com"})
sys.exit(b"BASE_URL must start with" not in c.getresponse().read())
P
then echo "[ ok ] a wrong BASE_URL is explained"; else echo "[FAIL] a wrong BASE_URL is explained"; fails=$((fails + 1)); fi
kill "${pids[1]}"; wait "${pids[1]}" 2>/dev/null
ask 'anyone'
expect "without the proxy: how to start it" 'cannot reach the proxy.*make proxy'
ask 'xyz'
expect "still alive" 'cannot reach the proxy'
type_text $'\x04'
expect "Ctrl-D exits" 'Bye!.*/home \$ '
ask 'ps'
expect "no process is left behind" 'PID.*sh.*ps.*/home \$ '
absent "no sleep is left" 'sleep'
ask 'ls /home'
expect "no temporary file is left" 't\.c'
absent "really none" 'astracode\.tmp|no\.txt|late\.txt'
ask 'echo -n > /etc/astracode.conf'
ask 'astracode'
expect "an empty configuration says what is missing" 'missing: BASE_URL API_KEY MODEL.*vim /etc/astracode.conf'
qemu_stop

# 没有 astracode.conf 时由模板生成, 已有的不覆盖
mkdir -p "$tmp/new"
make -s ASTRACODE_CONF="$tmp/new/astracode.conf" "$tmp/new/astracode.conf" > /dev/null 2>&1
if cmp -s "$tmp/new/astracode.conf" src/user/sysroot/etc/astracode.conf.example; then echo "[ ok ] the template is copied"; else echo "[FAIL] the template is copied"; fails=$((fails + 1)); fi
echo 'API_KEY=mine' > "$tmp/new/astracode.conf"
make -s ASTRACODE_CONF="$tmp/new/astracode.conf" "$tmp/new/astracode.conf" > /dev/null 2>&1
if grep -q mine "$tmp/new/astracode.conf"; then echo "[ ok ] an existing file is kept"; else echo "[FAIL] an existing file is kept"; fails=$((fails + 1)); fi

if [ $fails = 0 ]; then echo "agenttest : all passed"; else echo "agenttest : $fails failed, log in $log"; exit 1; fi
