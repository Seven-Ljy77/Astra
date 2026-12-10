# test_12: 只读段不可写 —— 向.rodata里的字符串写入, 进程应当被内核终止 (退出码-1)
	.text
	.globl _start
_start:
	la t0, str
	li t1, 'H'
	sb t1, 0(t0)
	li a0, 0
	li a7, 6
	ecall
	.section .rodata
str:	.string "hello"
