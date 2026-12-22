#!/bin/sh
# 来源: 本项目原创。GPL v2。
# 在宿主机上用原生gcc编译Astra的libc.c和libm.c, 与glibc比较浮点输入输出和数学函数 (make libm-check)
# 用法: floatcheck.sh <sysroot目录> <放有sys/stat.h转发头文件的目录> <临时目录> [每项的次数]
set -e
here=$(dirname "$0"); sysroot=$1; inc=$2; out=$3; mkdir -p "$out"
for lib in libc libm; do
	# -funsigned-char: 与RISC-V一致; -ffp-contract=off: 不合并乘加, 与Astra gcc一致
	gcc -std=gnu11 -O1 -w -funsigned-char -ffp-contract=off -ffreestanding -fno-builtin -fno-stack-protector -U_FORTIFY_SOURCE \
		-nostdinc -I"$inc" -I"$sysroot/usr/include" -c "$sysroot/usr/lib/$lib.c" -o "$out/$lib.o"
	objcopy --prefix-symbols=as_ "$out/$lib.o"   # 所有符号加前缀, 不与glibc冲突
done
gcc -std=gnu11 -O1 -w -fno-builtin "$here/floatcheck.c" "$out/libc.o" "$out/libm.o" -o "$out/floatcheck" -lm
"$out/floatcheck" $4
