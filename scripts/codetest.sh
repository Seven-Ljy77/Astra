#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 浏览器编辑器 code 的服务端测试: 用 curl 代替网页, 检查读写文件、改名、运行程序和各种应当拒绝的请求;
# 网页终端用 wsterm.py (WebSocket客户端), 最后检查结束后没有留下进程
# 只使用本机的 127.0.0.1。用法: scripts/codetest.sh [make 参数...]; 需要 python3 和 curl
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh
mkdir -p test-logs
log=test-logs/codetest.log
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0
check() { # $1 = 说明, $2 = 实际, $3 = 期望
    if [ "$2" = "$3" ]; then echo "[ ok ] $1"; else echo "[FAIL] $1: got '${2:0:300}', want '$3'"; fails=$((fails + 1)); fi
}

make clean > /dev/null
make -j"$(nproc)" build "$@" > test-logs/codetest.build.log 2>&1 || { echo "BUILD-FAIL"; exit 1; }
fwd=$(free_ports)
url=http://127.0.0.1:$((fwd + 1))
qemu_start $log run PROG=sh FWD="$fwd" "$@"
qemu_wait '/home \$ ' 60 || { echo "[FAIL] no shell prompt"; qemu_stop; exit 1; }
qemu_send $'code &\r'
qemu_wait 'code: listening on port 81' 20 || { echo "[FAIL] code does not start"; qemu_stop; exit 1; }

req() { curl -s -m 90 -H 'X-Astra: 1' "$@"; }                        # 返回正文
code() { req -o /dev/null -w '%{http_code}' --path-as-is "$@"; }     # 返回状态码
etag() { req -I "$url/fs$1" | tr -d '\r' | sed -n 's/^ETag: //p'; }
save() { printf '%s' "$1" > "$tmp/body"; code -X PUT --data-binary "@$tmp/body" "$url/fs$2" "${@:3}"; }
run() { req --data-binary "${2-}" "$url/run$1"; }
summary() { tail -1 | sed 's/[0-9]* ms/N ms/g'; }

check "the editor page" "$(req "$url/" | cmp - src/user/sysroot/lib/code/index.html && echo same)" same
check "the terminal script of the page" "$(req "$url/term.js" | cmp - src/user/sysroot/lib/code/term.js && echo same)" same
check "list a directory" "$(req "$url/fs/home" | python3 -I -c 'import json,sys; print([e["dir"] for e in json.load(sys.stdin) if e["name"] == "demo"])')" "[True]"
check "read a file" "$(req "$url/fs/home/demo/sort.c" | cmp - src/user/sysroot/home/demo/sort.c && echo same)" same

# 保存
check "create a file" "$(save 'one' /home/a.txt -H 'If-None-Match: *')" 201
check "create does not overwrite" "$(save 'two' /home/a.txt -H 'If-None-Match: *')" 412
tag=$(etag /home/a.txt)
check "save with the right ETag" "$(save 'three' /home/a.txt -H "If-Match: $tag")" 200
check "save with an old ETag is refused" "$(save 'four' /home/a.txt -H "If-Match: $tag")" 412
check "the refused save changed nothing" "$(req "$url/fs/home/a.txt")" three
head -c 3000000 /dev/urandom > "$tmp/big"
check "save 3 MB" "$(code -T "$tmp/big" "$url/fs/home/big")" 201
check "read it back" "$(req "$url/fs/home/big" | cmp - "$tmp/big" && echo same)" same
check "a file that is too large: 413" "$(code -X PUT -H 'Content-Length: 5000000' -H 'Expect:' -d x "$url/fs/home/b")" 413
# 只发一半就断开: 原来的文件不变
exec 8<> "/dev/tcp/127.0.0.1/$((fwd + 1))"
printf 'PUT /fs/home/a.txt HTTP/1.0\r\nX-Astra: 1\r\nContent-Length: 1000\r\n\r\nhalf' >&8
exec 8>&-
sleep 1
check "an interrupted save changed nothing" "$(req "$url/fs/home/a.txt")" three
check "an empty file, name with a space and Chinese" "$(save '' '/home/%E4%BD%A0%20%E5%A5%BD.txt')" 201
check "it is listed" "$(req "$url/fs/home" | grep -c '"你 好.txt"')" 1

# 目录、改名、删除
check "make a directory" "$(code -X POST "$url/mkdir/home/d")" 204
check "rename" "$(code -d /home/d/b.txt "$url/rename/home/a.txt")" 204
check "the new name has the content" "$(req "$url/fs/home/d/b.txt")" three
check "rename does not overwrite" "$(code -d /home/d/b.txt "$url/rename/home/big")" 409
check "a directory with files cannot be deleted" "$(code -X DELETE "$url/fs/home/d")" 409
check "delete" "$(code -X DELETE "$url/fs/home/d/b.txt") $(code -X DELETE "$url/fs/home/d") $(code "$url/fs/home/d")" "204 204 404"

# 应当拒绝的请求
check "files outside /home cannot be changed" "$(save x /lib/libc.c) $(code -X DELETE "$url/fs/bin/ls") $(code -d /bin/x "$url/rename/home/big")" "403 403 403"
check ".. is refused" "$(save x /home/../x) $(save x /home/%2e%2e/x) $(code "$url/fs/home/../bin")" "400 400 400"
check "a name that is too long is refused" "$(save x "/home/$(printf 'x%.0s' $(seq 60))")" 400
check "changes without the X-Astra header are refused" \
    "$(curl -s -m 20 -o /dev/null -w '%{http_code}' -X DELETE "$url/fs/home/big") $(curl -s -m 20 -o /dev/null -w '%{http_code}' -d '' "$url/run/home/demo/hello.c")" "403 403"
check "another site asking for permission is refused" "$(curl -s -m 20 -o /dev/null -w '%{http_code}' -X OPTIONS -H 'Origin: http://evil.example' "$url/fs/home/big")" 501
check "another host name is refused" "$(code -H 'Host: evil.example' "$url/fs/home") $(code -H 'Host: 1.2.3.4.evil.example:80' "$url/")" "403 403"

# 运行
check "run a C program" "$(run /home/demo/hello.c 'x y' | tr '\n' '|' | sed 's/[0-9]* ms/N ms/g')" \
    "hello, world!|argv[0] = hello.c|argv[1] = x|argv[2] = y||[compile N ms, run N ms, exit 0]|"
save $'import sys\nprint(sys.argv[1:], sys.stdin.read().split())\nprint(open("note.txt").read())\n' /home/t.py > /dev/null
save 'next to it' /home/note.txt > /dev/null
check "run a Python program: arguments, input, files next to it" "$(run /home/t.py $'p q\n1 2\n3' | head -3 | tr '\n' '|')" \
    "['p', 'q'] ['1', '2', '3']|next to it||"
save $'#include <math.h>\n#include <stdio.h>\nint main(void)\n{\n\tprintf("%.3f\\n", sqrt(2))\n\treturn 3;\n}\n' /home/t.c > /dev/null
check "compile errors give the line" "$(run /home/t.c | head -1)" "/home/t.c:6:2: error: expected ';' before 'return'"
save $'#include <math.h>\n#include <stdio.h>\nint main(void)\n{\n\tprintf("%.3f\\n", sqrt(2));\n\treturn 3;\n}\n' /home/t.c > /dev/null
check "the math library and the exit code" "$(run /home/t.c | sed 's/[0-9]* ms/N ms/g' | tr '\n' '|')" "1.414||[compile N ms, run N ms, exit 3]|"
save $'#include <stdio.h>\nint main(void)\n{\n\tfor (;;)\n\t\tputs("again and again");\n}\n' /home/loop.c > /dev/null
check "endless output is stopped" "$(run /home/loop.c | summary)" "[compile N ms, run N ms, stopped: too slow or too much output]"
save $'#include <unistd.h>\nint main(void)\n{\n\tfork();\n\tfor (;;)\n\t\t;\n}\n' /home/loop.c > /dev/null
curl -s -m 2 -H 'X-Astra: 1' -d '' "$url/run/home/loop.c" > /dev/null   # 2秒后断开, 相当于点"停止"
sleep 1
qemu_send $'ps; echo\r'
qemu_wait 'PID +PPID' 20
sleep 1
check "leaving stops the program and its children" "$(tr -d '\r' < $log | sed -n '/PID  *PPID/,$p' | grep -c 'loop\|\.http-')" 0
check "no temporary files are left" "$(req "$url/fs/" | grep -c '"home"'; req "$url/fs/" | grep -c '\.http-')" $'1\n0'
check "the editor still works" "$(run /home/demo/hello.c | head -1)" "hello, world!"

# 网页终端
python3 -I scripts/wsterm.py $((fwd + 1)) test | tee test-logs/codetest.term.log
fails=$((fails + $(grep -c '^\[FAIL\]' test-logs/codetest.term.log)))
grep -q 'a fifth one is refused' test-logs/codetest.term.log || { echo "[FAIL] the terminal tests did not finish"; fails=$((fails + 1)); }
# 串口上运行ps, 数出名字匹配$2的进程 (NAME列在最后)
processes() { # $1 = 标记, $2 = 名字
    qemu_send $'ps\r'
    sleep 1
    qemu_send "echo ps-$1"$'\r'
    qemu_wait "^ps-$1" 30
    tr -d '\r' < $log | awk -v mark="ps-$1" -v re=" ($2)\$" \
        '/PID +PPID/ { n = 0; on = 1 } on && $0 ~ re { n++ } index($0, mark) == 1 { print n + 0; exit }'
}
sleep 4   # 挂断后最多2秒强制结束
check "closed terminals leave no process" "$(processes closed 'sh|sleep|python|cat')" 1     # 只剩串口上的sh

# 关掉网页: 连同后台任务一起结束
python3 -I scripts/wsterm.py $((fwd + 1)) hold 1 > /dev/null
sleep 4
check "closing the page ends everything in the terminal" "$(processes page 'sh|sleep')" 1

# code退出: 打开着的终端随之结束
python3 -I scripts/wsterm.py $((fwd + 1)) hold 60 > "$tmp/hold" &
holder=$!
for i in $(seq 60); do grep -q holding "$tmp/hold" && break; sleep 0.5; done
codepid=$(tr -d '\r' < $log | sed -n 's/^\[1\] \([0-9]*\)$/\1/p' | head -1)
qemu_send "kill $codepid"$'\r'
wait $holder
check "killing code closes the open terminal" "$(tail -1 "$tmp/hold")" closed
sleep 4
check "and leaves no process" "$(processes code 'sh|sleep|code')" 1
qemu_stop

if [ $fails = 0 ]; then echo "codetest: all passed"; else echo "codetest: $fails failed, log in $log"; exit 1; fi
