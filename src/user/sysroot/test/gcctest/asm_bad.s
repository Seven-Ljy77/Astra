# test_12: 汇编错误 —— gcc应当报告错误的位置并以非0退出, 不生成输出文件
	.text
	.globl _start
_start:
	addi a0, a0, 5000
	lw a0, a1
	foo a0, a1
	j nowhere
