#!/bin/bash
# 来源: 本项目原创。GPL v2。
# 完整回归: 依次运行全部测试 (与CI相同), 每组打印一行结果与耗时; 全部通过返回0
# 每组最多25分钟, 输出在 test-logs/full-<名字>.log, 汇总在 test-logs/full.txt
cd "$(dirname "$0")/.." || exit 1
mkdir -p test-logs
bad=0
run() { # $1 = 名字, 其余是命令
    local name=$1 start=$SECONDS ret; shift
    timeout 1500 "$@" > "test-logs/full-$name.log" 2>&1; ret=$?
    [ $ret = 0 ] || bad=1
    printf '%-12s %s  %ds\n' "$name" "$([ $ret = 0 ] && echo PASS || echo "FAIL (exit $ret)")" $((SECONDS - start)) | tee -a test-logs/full.txt
}
: > test-logs/full.txt
CARGO=$(command -v cargo || echo "$HOME/.cargo/bin/cargo")
run cargo sh -c "cd src/kernel/rust && CARGO_TARGET_DIR=../../../target/rust $CARGO test --target x86_64-unknown-linux-gnu"
run asm make gcc-asmcheck
run libm make libm-check
run python make python-check
run test make test
run rust0 make test RUST=0
run fslog0 make test FSLOG=0
run labtest make labtest
run crashtest make crashtest
run jobtest make jobtest
run panictest make panictest
run nettest make nettest
run codetest make codetest
run agenttest make agenttest
run demo make demo
exit $bad
