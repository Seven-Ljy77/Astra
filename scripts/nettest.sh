#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 宿主机与 Astra 之间的 TCP 测试: wget 从宿主机下载, httpd 再把同一个文件发回来, 比较内容
# 只使用本机的 127.0.0.1, 不需要能上网。用法: scripts/nettest.sh [make 参数...]; 需要 python3 和 curl
cd "$(dirname "$0")/.." || exit 1
. scripts/lib.sh
mkdir -p test-logs
log=test-logs/nettest.log
tmp=$(mktemp -d)
server=
cleanup() { [ -n "$server" ] && kill "$server" 2>/dev/null; rm -rf "$tmp"; }
trap cleanup EXIT
fails=0
check() { # $1 = 说明, 其余是命令
    local what=$1; shift
    if "$@" > /dev/null 2>&1; then echo "[ ok ] $what"; else echo "[FAIL] $what"; fails=$((fails + 1)); fi
}
# 在 Astra 的 shell 里执行一条命令, 等到它的输出出现 (期望的内容不能出现在命令本身里, 因为会回显)
guest() { # $1 = 命令, $2 = 期望的输出 (正则), $3 = 超时秒数
    qemu_send "$1"$'\r'
    qemu_wait "$2" "${3:-30}"
}

make clean > /dev/null
make -j"$(nproc)" build "$@" > test-logs/nettest.build.log 2>&1 || { echo "BUILD-FAIL"; exit 1; }

mkdir "$tmp/www"
head -c 5000000 /dev/urandom > "$tmp/www/big"
(cd "$tmp/www" && exec python3 -I -u -m http.server 0 --bind 127.0.0.1) > "$tmp/server.log" 2>&1 &
server=$!
for _ in $(seq 50); do grep -q "port" "$tmp/server.log" && break; sleep 0.1; done
port=$(sed -n 's/.* port \([0-9]*\) .*/\1/p' "$tmp/server.log" | head -1)
fwd=$(python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])')
url=http://127.0.0.1:$fwd

qemu_start $log run PROG=sh FWD="$fwd" "$@"
qemu_wait '/home \$ ' 60 || { echo "[FAIL] no shell prompt"; qemu_stop; exit 1; }

check "wget downloads 5 MB from the host" guest "wget -O /big http://10.0.2.2:$port/big" '/big: 5000000 bytes' 60
check "wget reports 404" guest "wget http://10.0.2.2:$port/none" 'the server answered 404'
check "httpd starts in the background" guest "httpd / &" 'listening on port 80'
check "httpd returns the same 5 MB" sh -c "curl -s -m 60 $url/big | cmp - $tmp/www/big"
check "httpd returns a source file" sh -c "curl -s -m 20 $url/home/demo/bench.c | cmp - src/user/sysroot/home/demo/bench.c"
check "httpd returns the welcome page" sh -c "curl -s -m 20 $url/home/Astra.html | cmp - src/user/sysroot/home/Astra.html"
check "httpd lists a directory" sh -c "curl -s -m 20 $url/home/demo | grep -q 'href=\"/home/demo/bench.c\"'"
status() { [ "$(curl -s -m 20 -o /dev/null -w '%{http_code}' --path-as-is "$@")" = "$want" ]; }
want=404 check "missing file: 404" status "$url/nothing"
want=403 check "leaving the directory: 403" status "$url/home/../../x"
want=501 check "POST: 501, the answer is not lost" status -d "some data" "$url/"
want=200 check "HEAD" status -I "$url/big"
# 欢迎页用到的两个接口: 系统状态, 编译并运行示例
check "system status is valid JSON and lists httpd" sh -c "curl -s -m 20 $url/api/status | python3 -I -c 'import json, sys; s = json.load(sys.stdin); assert 0 < s[\"mem_free\"] < s[\"mem_total\"] and any(p[\"name\"] == \"httpd\" for p in s[\"procs\"])'"
check "compile and run a C example" sh -c "curl -s -m 60 -X POST $url/api/run/hello.c | tr '\n' ' ' | grep -q '^hello, world!.*exit 0\] \$'"
check "the C and Python examples draw the same picture" sh -c "for f in mandel.c mandel.py; do curl -s -m 60 -X POST $url/api/run/\$f | head -23 > $tmp/\$f; done; [ \$(wc -l < $tmp/mandel.c) = 23 ] && cmp $tmp/mandel.c $tmp/mandel.py"
want=404 check "other programs cannot be run: 404" status -X POST "$url/api/run/bench.c"

# 一个只连接不说话的客户, 同时 12 个下载
exec 8<> "/dev/tcp/127.0.0.1/$fwd"
pids=()
for i in $(seq 12); do
    (curl -s -m 60 "$url/big" | cmp -s - "$tmp/www/big") &
    pids+=($!)
done
ok=true
for p in "${pids[@]}"; do wait "$p" || ok=false; done
exec 8>&-
check "12 downloads at the same time next to a silent client" $ok
# 下载到一半就离开的客户不影响后面的
for _ in 1 2 3 4 5; do curl -s -m 20 "$url/big" 2>/dev/null | head -c 100000 > /dev/null; done
check "httpd survives clients that leave early" sh -c "curl -s -m 60 $url/big | cmp - $tmp/www/big"
check "the shell is still alive" guest 'ls /home/demo/bench.c' 'bench.c +file +size='
qemu_stop

if [ $fails = 0 ]; then echo "nettest : all passed"; else echo "nettest : $fails failed, log in $log"; exit 1; fi
