# abi_c.c 调用的汇编函数: 参数和返回值按RISC-V psABI (LP64D) 的规定放在寄存器和栈上
	.text
	.globl abi_mix
abi_mix:                     # a0 = int, fa0 = double, a1 = long, fa1 = float -> fa0
	li t0, 1000
	mul a0, a0, t0
	fcvt.d.w ft0, a0
	li t0, 100
	fcvt.d.w ft1, t0
	fmadd.d ft0, fa0, ft1, ft0
	li t0, 10
	mul a1, a1, t0
	fcvt.d.l ft1, a1
	fadd.d ft0, ft0, ft1
	fcvt.d.s ft1, fa1
	fadd.d fa0, ft0, ft1
	ret

	.globl abi_swap
abi_swap:                    # struct {double, double}: fa0, fa1
	fmv.d ft0, fa0
	fmv.d fa0, fa1
	fmv.d fa1, ft0
	ret

	.globl abi_next
abi_next:                    # struct {float, int}: fa0, a0
	fadd.s fa0, fa0, fa0
	addiw a0, a0, 1
	ret

	.globl abi_pair
abi_pair:                    # struct {long, char}: a0, a1 (a1的高位没有定义)
	andi t0, a1, 255
	slli a1, a0, 8           # 故意在高位留下无关的内容
	srli a1, a1, 8
	ori a1, a1, 0
	li t1, 0x5500
	or a1, a1, t1
	mv a0, t0
	ret

	.globl abi_ninth
abi_ninth:                   # 第9个double: fa寄存器用完, 放在a0
	fmv.d.x fa0, a0
	ret

	.globl abi_stack
abi_stack:                   # 7个long用掉a0~a6, double在fa0, 结构体一半在a7一半在栈上
	lbu t0, 0(sp)
	add a0, a7, t0
	ret

	.globl abi_second
abi_second:                  # 可变参数里的double在整数寄存器里: a0 = n, a1, a2
	fmv.d.x fa0, a2
	ret

	.globl abi_big
abi_big:                     # 大于16字节的结构体: a0是副本的地址, 可以随意修改
	fld fa0, 16(a0)
	sd zero, 16(a0)
	ret

	.globl abi_make_big
abi_make_big:                # a0 = 存放返回值的地址 (隐藏的参数), 也要作为返回值
	fsd fa0, 0(a0)
	fsd fa0, 8(a0)
	fsd fa0, 16(a0)
	ret

	.globl abi_uint
abi_uint:                    # 32位无符号数在寄存器里也是符号扩展的: 不是这样就返回0
	sext.w t0, a0
	beq t0, a0, 1f
	li a0, 0
1:	ret

	.globl abi_call
abi_call:                    # 调用C函数: Point在fa0 fa1, unsigned在a0, float在fa2, Mixed在fa3和a1
	addi sp, sp, -16
	sd ra, 8(sp)
	mv t0, a0
	li t1, 3
	fcvt.d.w fa0, t1
	li t1, 2
	fcvt.d.w fa1, t1
	fdiv.d fa0, fa0, fa1     # 1.5
	li t1, 5
	fcvt.d.w ft0, t1
	fdiv.d fa1, ft0, fa1     # 2.5
	li a0, -1
	li t1, 1
	fcvt.s.w fa2, t1
	li t1, 2
	fcvt.s.w ft0, t1
	fdiv.s fa2, fa2, ft0     # 0.5f
	li t1, 3
	fcvt.s.w fa3, t1
	li a1, -7
	jalr t0
	fcvt.l.d a0, fa0, rtz
	ld ra, 8(sp)
	addi sp, sp, 16
	ret
