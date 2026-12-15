# test_12: 最简单的汇编程序, 直接用ecall输出一行并以0退出 (gcc -nostdlib)
	.text
	.globl _start
_start:
	li a0, 1            # fd = 标准输出
	li a1, 15           # 长度 (Astra的write参数顺序: fd, len, addr)
	la a2, msg
	li a7, 13           # SYS_write
	ecall
	li a0, 0
	li a7, 6            # SYS_exit
	ecall

	.section .rodata
msg:
	.string "hello from asm\n"
