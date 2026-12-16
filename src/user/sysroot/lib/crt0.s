# crt0.s: Astra gcc编译的程序的入口与系统调用桩代码 (Astra拓展)
# gcc在链接时自动加入这个文件 (除非使用 -nostdlib)

	.text
	.globl _start
# 程序入口: exec之后 a0 = argc, a1 = argv, sp指向用户栈
# 交给libc的__libc_start_main: 它初始化标准输入输出, 调用main, 再用main的返回值调用exit
_start:
	call __libc_start_main
1:	j 1b

# long __syscall(long num, long a0, long a1, long a2, long a3, long a4, long a5)
# 系统调用号放a7, 参数依次放a0~a5, 返回值在a0 (与Astra内核的约定一致)
	.globl __syscall
__syscall:
	mv a7, a0
	mv a0, a1
	mv a1, a2
	mv a2, a3
	mv a3, a4
	mv a4, a5
	mv a5, a6
	ecall
	ret

# double __fsqrt_d(double); float __fsqrt_s(float): 硬件开方指令 (Astra gcc不支持内联汇编, libm.c通过它们使用)
	.globl __fsqrt_d
__fsqrt_d:
	fsqrt.d fa0, fa0
	ret
	.globl __fsqrt_s
__fsqrt_s:
	fsqrt.s fa0, fa0
	ret

# 信号处理函数返回后跳到这里 (内核把处理函数的ra设成它的地址)
# 此时sp正好指向内核压在用户栈上的sigframe, 直接发起sigreturn (系统调用50), 它不会返回
	.globl __sigreturn
__sigreturn:
	li a7, 50
	ecall
