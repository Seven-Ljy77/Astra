# 来源: ECNU-OSLAB-2026 课程框架的 Makefile，本项目拆分并扩充，GPL v2。
# 构建选项: 启动哪个程序、lab测试、对照实验与各拓展的开关 (都会变成编译器的-D选项, 改变后需要make clean)

# 默认(TEST=0)是Lab9及拓展后的完整系统: 工具在/bin、/sbin、/usr/bin, 测试程序在/test, initcode通过fork+exec启动其中一个
#   make run                 启动/bin/sh
#   make run PROG=test_2     启动/test/test_2 (test_1 ~ test_24)
# Lab7/Lab8的实验测试: make run TEST=<编号>, 1~3由src/user/initcode.c解释, 4~7由src/kernel/fs/selftest.c解释
# 这些测试要求磁盘布局保持原样, 所以磁盘里只放ABCD.txt/abcd.txt, 内核也不创建/dev
# (切换TEST或PROG后请先make clean)
# Lab7的buffer测试(2/3)需要把N_BUFFER缩小到N_BUFFER_TEST
TEST ?= 0
PROG ?= sh
# initcode启动的程序在磁盘上的目录, 由它的源码在哪个目录决定
PROG_SRC = $(foreach d, bin sbin usr.bin test, $(wildcard $(UserPath)/$(d)/$(PROG).c))
INIT_DIR = $(if $(filter gcc python,$(PROG)),usr/bin,$(subst usr.bin,usr/bin,$(notdir $(patsubst %/,%,$(dir $(PROG_SRC))))))
ifeq ($(INIT_DIR),)
$(error no such program: PROG=$(PROG))
endif
CFLAGS += -DTEST_CASE=$(TEST) -DINIT_PROG=$(PROG) -DINIT_DIR=$(INIT_DIR)
ifeq ($(SCHED),rr)
CFLAGS += -DSCHED_RR
endif
ifeq ($(EAGER_FORK),1)
CFLAGS += -DEAGER_FORK
endif

# 对照实验: make run NO_SHOOTDOWN=1 撤销映射后不刷新其他核的TLB (Astra拓展十二, test_18第7项会失败)
ifeq ($(NO_SHOOTDOWN),1)
CFLAGS += -DNO_SHOOTDOWN
endif
# 对照实验: make run NO_BORROW=1 磁盘缓冲区不向用户区借页 (test_16第6项会失败)
ifeq ($(NO_BORROW),1)
CFLAGS += -DNO_BORROW
endif
ifneq ($(TEST),0)
CFLAGS += -DLAB_SELFTEST
endif
ifneq ($(filter 2 3,$(TEST)),)
CFLAGS += -DFS_TEST_BUFFER
endif
# 文件系统日志 (Astra拓展九, 见src/kernel/fs/log.c)
#   make run FSLOG=0   不使用日志, 每次修改直接写盘 (与基础版本相同, 用于对比)
#   make run CRASH=1   内核支持断电实验 (sys_crash), 配合scripts/crashtest.sh
# lab7/lab8的测试(TEST!=0)检查的是基础版本的行为, 始终不使用日志
FSLOG ?= 1
ifeq ($(FSLOG)$(TEST),10)
CFLAGS += -DFS_LOG
endif
ifeq ($(CRASH),1)
CFLAGS += -DFS_CRASH
endif
#   make run PANIC_TEST=1   提供触发内核panic的系统调用 (/test/panic), 配合scripts/panictest.sh
ifeq ($(PANIC_TEST),1)
CFLAGS += -DPANIC_TEST
endif
# Lab8的文件系统自测在内核态运行(TEST=4~7), 见src/kernel/fs/selftest.c
ifneq ($(filter 4 5 6 7,$(TEST)),)
CFLAGS += -DFS_SELFTEST
endif

# RUST: 是否编译内核中的全部Rust代码 (Astra拓展, 源码在src/kernel/rust: ELF解析和网络协议栈)
# cargo把它编译成no_std静态库libastra_rs.a, 与C的目标文件一起链接进kernel.elf
#   make run           默认RUST=1, 需要Rust工具链和riscv64gc-unknown-none-elf目标
#   make run RUST=0    不编译任何Rust代码 (没有Rust工具链的环境可以用它):
#                      ELF解析改用C版本; 网络协议栈没有C版本, 所以没有网络
RUST ?= 1
# rustup默认把cargo装在~/.cargo/bin, 非交互shell的PATH里可能没有它
CARGO ?= $(shell command -v cargo 2>/dev/null || echo $(HOME)/.cargo/bin/cargo)
RustPath = $(KernelPath)/rust
RUST_TARGET = riscv64gc-unknown-none-elf
RustLib = $(TARGET)/rust/$(RUST_TARGET)/release/libastra_rs.a
ifeq ($(RUST),1)
CFLAGS += -DASTRA_RUST
KernelLIB = $(RustLib)
else
KernelLIB =
endif
