# test_12: 函数调用、栈、循环与乘除法; 退出码是检查失败的个数
	.text
	.globl _start
_start:
	li s1, 0                # s1: 失败计数

	li a0, 5
	call fact               # 5! = 120
	li t0, 120
	beq a0, t0, 1f
	addi s1, s1, 1
1:
	li a0, 1071
	li a1, 462
	call gcd                # gcd(1071, 462) = 21
	li t0, 21
	beq a0, t0, 1f
	addi s1, s1, 1
1:
	li a0, -7
	li a1, 2
	div t1, a0, a1          # -3 (向零取整)
	rem t2, a0, a1          # -1
	li t0, -3
	bne t1, t0, 2f
	li t0, -1
	bne t2, t0, 2f
	divu t1, a0, a1         # 无符号: 0x7ffffffffffffffc
	srli t1, t1, 60
	li t0, 7
	beq t1, t0, 1f
2:	addi s1, s1, 1
1:
	mv a0, s1
	li a7, 6
	ecall

# long fact(long n): 递归, 使用栈保存ra和n
fact:
	addi sp, sp, -16
	sd ra, 8(sp)
	sd a0, 0(sp)
	li t0, 1
	ble a0, t0, 1f
	addi a0, a0, -1
	call fact
	ld t0, 0(sp)
	mul a0, a0, t0
	j 2f
1:	li a0, 1
2:	ld ra, 8(sp)
	addi sp, sp, 16
	ret

# long gcd(long a, long b): 循环
gcd:
	beqz a1, 1f
	rem t0, a0, a1
	mv a0, a1
	mv a1, t0
	j gcd
1:	ret
