#!/bin/bash
# 来源: 本项目原创，拓展十六。GPL v2。
# 在宿主机上检查 Python 解释器: 对 src/user/sysroot/test/pytest 下的每个程序, 比较
#   - 宿主机版解释器的输出
#   - 预期输出 tNN_*.out
#   - 宿主机的 CPython 的输出 (有 python3.10 时; 其他版本的出错信息不同, 跳过)
#
# 用法: scripts/pycheck.sh <宿主机版解释器>     检查 (make python-check)
#       scripts/pycheck.sh --update           用 CPython 重新生成预期输出
set -u
cd "$(dirname "$0")/.." || exit 1
dir=$PWD/src/user/sysroot/test/pytest
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

ref=
python3 -c 'import sys; sys.exit(sys.version_info[:2] != (3, 10))' 2> /dev/null && ref=1
# 在临时目录里运行 (程序会创建文件); 出错信息里的路径换成 Astra 磁盘上的路径
run_in() { # $1 = 程序, 其余是解释器命令
    local f=$1
    shift
    (cd "$work" && "$@" "$dir/$f.py" 2>&1 | sed "s#$dir/#/test/pytest/#g")
}

if [ "${1:-}" = --update ]; then
    [ -n "$ref" ] || { echo "need python3.10"; exit 1; }
    for f in "$dir"/t*.py; do
        n=$(basename "$f" .py)
        run_in "$n" python3 -I -u > "$dir/$n.out"
    done
    exit 0
fi

py=$(realpath "$1")
fail=0
for f in "$dir"/t*.py; do
    n=$(basename "$f" .py)
    res=ok
    run_in "$n" "$py" > "$work/a"
    cmp -s "$work/a" "$dir/$n.out" || { res=FAIL; diff "$work/a" "$dir/$n.out" | head -10; }
    if [ -n "$ref" ]; then
        run_in "$n" python3 -I -u > "$work/b"
        cmp -s "$work/b" "$dir/$n.out" || { res="FAIL (expected output is stale)"; diff "$work/b" "$dir/$n.out" | head -10; }
    fi
    [ "$res" = ok ] || fail=1
    printf '%-16s %s\n' "$n" "$res"
done
[ -n "$ref" ] || echo "(no python3.10: not compared with CPython)"
exit $fail
