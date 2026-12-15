# test_12: .data/.bss/.rodata、各种宽度的数据、.equ、.align、li的64位常量; 退出码按位表示失败的检查 (第k项失败则第k位为1)
	.equ COUNT, 4
	.text
	.globl _start
_start:
	li s1, 0
	# 1. .dword表的求和 (数据段)
	la t0, table
	li t1, COUNT
	li t2, 0
1:	ld t3, 0(t0)
	add t2, t2, t3
	addi t0, t0, 8
	addi t1, t1, -1
	bnez t1, 1b
	li t3, 0x0f0f0f0f0f0f0f0d      # 各字节 1+2+4+8, 最低字节 1+2+4+6
	beq t2, t3, 1f
	ori s1, s1, 1
1:
	# 2. bss初始为0, 可写
	la t0, buf
	ld t1, 0(t0)
	bnez t1, 2f
	li t1, 42
	sd t1, 8(t0)
	ld t2, 8(t0)
	beq t1, t2, 1f
2:	ori s1, s1, 2
1:
	# 3. 带符号/无符号的窄加载
	la t0, bytes
	lb t1, 0(t0)            # 0xff -> -1
	lbu t2, 0(t0)           # 255
	lh t3, 2(t0)            # 0x8000 -> -32768
	lwu t4, 4(t0)           # 0xfffffffe -> 4294967294
	li t5, -1
	bne t1, t5, 2f
	li t5, 255
	bne t2, t5, 2f
	li t5, -32768
	bne t3, t5, 2f
	li t5, 4294967294
	beq t4, t5, 1f
2:	ori s1, s1, 4
1:
	# 4. 数据里存放标签地址 (指针)
	la t0, ptr
	ld t1, 0(t0)
	la t2, table
	addi t2, t2, 16
	beq t1, t2, 1f
	ori s1, s1, 8
1:
	# 5. 字符串 (只读段)
	la t0, str
	lbu t1, 3(t0)
	li t2, 'l'
	beq t1, t2, 1f
	ori s1, s1, 16
1:
	mv a0, s1
	li a7, 6
	ecall

	.section .rodata
str:	.string "hello"

	.data
	.align 3
table:	.dword 0x0101010101010101, 0x0202020202020202, 0x0404040404040404, 0x0808080808080806
ptr:	.dword table + 16
bytes:	.byte 0xff, 0
	.half 0x8000
	.word 0xfffffffe

	.bss
	.align 4
buf:	.zero 64
