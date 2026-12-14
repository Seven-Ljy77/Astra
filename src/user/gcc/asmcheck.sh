#!/bin/sh
# 来源: 本项目原创。GPL v2。
# 汇编器的交叉验证 (在宿主机上运行: make gcc-asmcheck)
# 随机生成几百条指令 (覆盖全部RV64IM指令、伪指令、li的各种边界常量、数据伪指令),
# 分别用GNU as + ld 和 Astra gcc 汇编, 逐字节比较代码段
set -e
GCC=$1
DIR=$2
mkdir -p "$DIR"
python3 - "$DIR/t.s" <<'PY'
import random, sys
regs = ['zero','ra','sp','gp','tp','t0','t1','t2','s0','s1'] + [f'a{i}' for i in range(8)] + [f's{i}' for i in range(2,12)] + ['t3','t4','t5','t6']
random.seed(1)
R = lambda: random.choice(regs)
T = lambda: f"L{random.randrange(40)}"
rtype = "add sub sll slt sltu xor srl sra or and addw subw sllw srlw sraw mul mulh mulhsu mulhu div divu rem remu mulw divw divuw remw remuw".split()
L = [".option norelax", ".text", ".globl _start", "_start:"]
for i in range(400):
    k = random.randrange(12)
    if k == 0: L.append(f"{random.choice(rtype)} {R()}, {R()}, {R()}")
    elif k == 1: L.append(f"{random.choice('addi slti sltiu xori ori andi addiw'.split())} {R()}, {R()}, {random.randint(-2048,2047)}")
    elif k == 2: L.append(f"{random.choice('lb lh lw ld lbu lhu lwu'.split())} {R()}, {random.randint(-2048,2047)}({R()})")
    elif k == 3: L.append(f"{random.choice('sb sh sw sd'.split())} {R()}, {random.randint(-2048,2047)}({R()})")
    elif k == 4: L.append(f"{random.choice('beq bne blt bge bltu bgeu'.split())} {R()}, {R()}, {T()}")
    elif k == 5: L.append(f"{random.choice(['slli','srli','srai'])} {R()}, {R()}, {random.randint(0,63)}")
    elif k == 6: L.append(f"{random.choice(['slliw','srliw','sraiw'])} {R()}, {R()}, {random.randint(0,31)}")
    elif k == 7: L.append(f"{random.choice(['lui','auipc'])} {R()}, {random.randint(0,0xfffff)}")
    elif k == 8: L.append(random.choice([f"jal {R()}, {T()}", f"jalr {R()}, {random.randint(-2048,2047)}({R()})", f"j {T()}", f"jal {T()}", f"jr {R()}", f"jalr {R()}", "ret", f"call {T()}", f"tail {T()}"]))
    elif k == 9: L.append(random.choice([f"mv {R()}, {R()}", f"not {R()}, {R()}", f"neg {R()}, {R()}", f"negw {R()}, {R()}", f"sext.w {R()}, {R()}", f"seqz {R()}, {R()}", f"snez {R()}, {R()}", f"sltz {R()}, {R()}", f"sgtz {R()}, {R()}", "nop", "ecall", "ebreak", f"rdtime {R()}", f"rdcycle {R()}", f"csrr {R()}, instret", f"lla {R()}, {T()}"]))
    elif k == 10: L.append(f"{random.choice(['beqz','bnez','blez','bgez','bltz','bgtz'])} {R()}, {T()}")
    else: L.append(f"{random.choice(['bgt','ble','bgtu','bleu'])} {R()}, {R()}, {T()}")
    if i % 10 == 0: L.append(f"L{i//10}:")
for v in [0,1,-1,2047,-2048,2048,-2049,0x800,0x12345,0x7fffffff,-0x80000000,0x7ffff800,0x80000000,0xffffffff,0x100000000,
          0x123456789abcdef0,-0x123456789,0x7fffffffffffffff,-0x8000000000000000,0xfff0000000,-0x7ffffffffffff800,1<<40,(1<<40)+1,0x1000,-4096]:
    L.append(f"li a0, {v}")
L += [".word 0x12345678, L3, L3+4", ".dword L5-4, 99", ".byte 1,2,3", ".align 3", '.string "hi\\n\\t\\x41\\101"', ".half 0xbeef", ".zero 3", ".align 2"]
open(sys.argv[1], "w").write("\n".join(L) + "\n")
PY
riscv64-linux-gnu-as -march=rv64im_zicsr -o "$DIR/t.o" "$DIR/t.s"
riscv64-linux-gnu-ld -Ttext=0x1000 -o "$DIR/t.gnu" "$DIR/t.o"
riscv64-linux-gnu-objcopy -O binary -j .text "$DIR/t.gnu" "$DIR/gnu.bin"
"$GCC" -nostdlib "$DIR/t.s" -o "$DIR/t.astra"
riscv64-linux-gnu-objcopy -O binary -j .text "$DIR/t.astra" "$DIR/astra.bin"
# GNU as会把代码节的大小补齐到节内最大的对齐值 (用nop即0x00000013填充):
# 比较Astra输出的全部字节, 并确认GNU多出的部分只是nop
N=$(wc -c < "$DIR/astra.bin")
EXTRA=$(tail -c +$((N + 1)) "$DIR/gnu.bin" | od -An -tx1 | tr -d ' \n' | sed 's/13000000//g')
if cmp -n "$N" "$DIR/gnu.bin" "$DIR/astra.bin" && [ -z "$EXTRA" ]; then
	echo "asmcheck: identical ($N bytes of .text, $(grep -c . "$DIR/t.s") source lines)"
else
	echo "asmcheck: MISMATCH"; exit 1
fi
