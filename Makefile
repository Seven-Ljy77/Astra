# 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。本项目在框架基础上增加了 Rust 链接、用户程序与磁盘映像、回归测试、对照开关等目标。
# 命令与参数的汇总 (含默认值) 见 docs/make.md; 增加或修改参数时请一起更新那里
.DEFAULT_GOAL := cr
PLATFORM ?= qemu
ifneq ($(PLATFORM),qemu)
ifneq ($(PLATFORM),vf2)
$(error unsupported PLATFORM: $(PLATFORM))
endif
endif

# 引入通用配置文件
include common.mk

# 自动探测本机可用的RISC-V工具链前缀
# common.mk中默认是riscv64-linux-gnu-, 但有些环境(例如macOS上的brew)装的是riscv64-unknown-elf-
# 探测不到任何工具链时保留common.mk中的默认值, 命令行传入的TOOLPREFIX优先级最高:
#   make TOOLPREFIX=riscv64-linux-gnu-
DETECTED_TOOLPREFIX := $(shell \
	for p in riscv64-linux-gnu- riscv64-unknown-elf- riscv64-elf- riscv64-none-elf-; do \
		if command -v $${p}gcc >/dev/null 2>&1; then echo $$p; break; fi; \
	done)
ifneq ($(DETECTED_TOOLPREFIX),)
TOOLPREFIX = $(DETECTED_TOOLPREFIX)
endif

# 配置CPU核心数量, QEMU固定为2
CPUNUM ?= 2
ifneq ($(CPUNUM),2)
$(error CPUNUM must be 2 for the QEMU lab configuration)
endif
TARGET = target/$(PLATFORM)
CFLAGS += -I$(TARGET)/user
ifeq ($(PLATFORM),vf2)
CFLAGS += -DVISIONFIVE2
endif
# 定义各模块路径
KernelPath = src/kernel
UserPath = src/user
MKFSPath = src/mkfs
# 磁盘映像 (由mkfs生成, QEMU启动时作为virtio磁盘挂载)
DISKIMG = $(TARGET)/mkfs/disk.img
MKFS = $(TARGET)/mkfs/mkfs
# 磁盘一致性检查工具 (宿主机上运行, Astra拓展九)
FSCK = $(TARGET)/mkfs/fsck
# 内核链接脚本
KERNEL_LD  = $(TARGET)/kernel/kernel.ld
# 用户程序链接脚本 (用户程序从USER_BASE = 0x1000开始执行)
USER_LD    = user.ld
# 测试程序的链接脚本 (没有initcode的单页限制)
USER_TEST_LD = user_test.ld
# 定义内核目标文件路径
ELFKernel = $(TARGET)/kernel/kernel-$(PLATFORM).elf
NakedKernel = $(TARGET)/kernel/kernel-$(PLATFORM).bin
# 定义用户程序的目标文件路径
ELFUser = $(TARGET)/user/initcode.elf
NakedUser = $(TARGET)/user/initcode.bin
# initcode数组的头文件 (由proc.c直接#include)
InitcodeHeader = $(TARGET)/user/initcode.h

# 收集内核源代码文件（.c和.S汇编文件）
KernelSourceFile = $(wildcard $(KernelPath)/*.c) $(wildcard $(KernelPath)/*.S)
KernelSourceFile += $(wildcard $(KernelPath)/*/*.c) $(wildcard $(KernelPath)/*/*.S)
# 用户程序的源码目录与磁盘目录对应 (参考Linux的目录标准FHS), 新增程序放对目录即可:
#   src/user/bin -> /bin          基本命令
#   src/user/sbin -> /sbin        系统管理
#   src/user/usr.bin -> /usr/bin  应用程序 (gcc/、python/各由多个文件组成, 单独链接, 也放在/usr/bin)
#   src/user/test -> /test        测试与实验程序
# src/user/lib是公共代码, 不单独成为程序: 系统调用与常用函数(USER_LIB_C)链接进每一个程序
USER_INIT_C = $(UserPath)/initcode.c
USER_LIB_C  = $(addprefix $(UserPath)/lib/, syscall.c help.c thread.c net.c)
# http.c只供网页服务器httpd和code使用, 不链接进其他程序
USER_HTTP_OBJ = $(TARGET)/user/lib/http.o
USER_HTTP_ELF = $(TARGET)/user/usr.bin/httpd.elf $(TARGET)/user/usr.bin/code.elf
# wsterm.c是code的网页终端, 只链接进code
USER_WSTERM_OBJ = $(TARGET)/user/lib/wsterm.o
USER_PROG_C = $(foreach d, bin sbin usr.bin test, $(wildcard $(UserPath)/$(d)/*.c))

# 生成目标文件（.o）路径列表
KernelOBJ = $(patsubst $(KernelPath)/%.S, $(TARGET)/kernel/%.o, $(filter %.S, $(KernelSourceFile)))
KernelOBJ += $(patsubst $(KernelPath)/%.c, $(TARGET)/kernel/%.o, $(filter %.c, $(KernelSourceFile)))
UserOBJ = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.o, $(USER_INIT_C))
USER_LIB_OBJ = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.o, $(USER_LIB_C))
USER_PROG_OBJ = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.o, $(USER_PROG_C))
USER_PROG_ELF = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.elf, $(USER_PROG_C))

# Astra的C编译器gcc (Astra拓展): 源码是src/user/gcc下的多个文件, 链接成一个/usr/bin/gcc
GCCPath  = $(UserPath)/gcc
# floatcheck.c是宿主机上的测试程序 (make libm-check), 不属于编译器
GCC_C    = $(filter-out %/floatcheck.c, $(wildcard $(GCCPath)/*.c))
GCC_OBJ  = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.o, $(GCC_C))
GCC_ELF  = $(TARGET)/user/gcc.elf
# Astra的Python解释器 (Astra拓展十六): src/user/python下的多个文件, 链接成/usr/bin/python
PYPath   = $(UserPath)/python
PY_C     = $(wildcard $(PYPath)/*.c)
PY_OBJ   = $(patsubst $(UserPath)/%.c, $(TARGET)/user/%.o, $(PY_C))
PY_ELF   = $(TARGET)/user/python.elf
# 宿主机版本的python (同一份源码), 用来与CPython对比输出
HOST_PY  = $(TARGET)/host/python
# gcc在Astra里用到的文本文件: 头文件放/usr/include, crt0.s、libc.c和数学库libm.c放/usr/lib;
# /home/demo是示例程序源码, /test/gcctest是编译器测试用例 (test_12、test_13使用)
# sysroot下的目录结构与磁盘相同
SYSROOT     = $(UserPath)/sysroot
DISK_INCLUDE = $(wildcard $(SYSROOT)/usr/include/*.h)
DISK_LIB     = $(wildcard $(SYSROOT)/usr/lib/*.c $(SYSROOT)/usr/lib/*.s)
DISK_HOME    = $(wildcard $(SYSROOT)/home/*.html)   # 展示用的欢迎页, 由httpd提供
DISK_DEMO    = $(wildcard $(SYSROOT)/home/demo/*)
DISK_GCCTEST  = $(wildcard $(SYSROOT)/test/gcctest/*)
# /usr/lib/python是用Python写的标准库模块, /test/pytest是解释器的测试程序与CPython给出的预期输出 (test_23使用)
DISK_PYLIB   = $(wildcard $(SYSROOT)/usr/lib/python/*.py)
# 浏览器编辑器code的网页
DISK_CODE    = $(wildcard $(SYSROOT)/usr/share/code/*)
DISK_PYTEST  = $(wildcard $(SYSROOT)/test/pytest/*)
# 宿主机版本的gcc (同一份源码, 用于开发时快速测试, 产生的ELF与Astra里的gcc相同)
HOST_GCC = $(TARGET)/host/gcc
# 对比测试 (test_14): /home/demo下的每个程序再用宿主机上真正的riscv64 gcc编译一份 (同样的libc.c、crt0.s和头文件),
# 放在磁盘的/test/ref/<名字>.ref (不放进用户的工作区/home); test_14在Astra里用/usr/bin/gcc编译同一份源码, 比较两者的运行结果
DEMO_C   = $(wildcard $(SYSROOT)/home/demo/*.c)
DEMO_REF = $(patsubst $(SYSROOT)/home/demo/%.c, $(TARGET)/ref/%.ref, $(DEMO_C))
REF_INC  = $(TARGET)/ref/include
REF_CFLAGS = -O1 -std=gnu11 -w -mcmodel=medany -march=rv64gc -mabi=lp64d -mno-relax
REF_CFLAGS += -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -fno-stack-protector
# 不把乘法和加法合并成一条指令 (少一次舍入, 结果的最后一位可能不同): Astra gcc不做这种合并
REF_CFLAGS += -ffp-contract=off
# 需要数学库的示例 (在Astra里编译时要加 -lm)
REF_LIBM = orbit
REF_CFLAGS += -fno-pie -no-pie -nostdlib -nostdinc -I$(REF_INC) -I$(SYSROOT)/usr/include

# QEMU模拟器配置
QEMU     = qemu-system-riscv64  # 指定QEMU程序
QEMUOPTS = -machine virt -bios default -kernel $(ELFKernel)  # 使用OpenSBI启动S-mode内核
QEMUOPTS += -m 130M -smp $(CPUNUM) -nographic  # 物理内存从0x80000000到0x88200000
QEMUOPTS += -drive file=$(DISKIMG),if=none,format=raw,id=x0  # 初始磁盘映像
QEMUOPTS += -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0  # 虚拟磁盘设备
# 虚拟网卡 (Astra拓展十五): QEMU的用户态网络, 不需要root权限
#   内核是10.0.2.15, 网关10.0.2.2就是宿主机, 域名服务器10.0.2.3
#   make run NET=0     没有网卡, 只能用回环地址
#   make run PCAP=1    把收发的每一帧记录到target/net.pcap, 可以用Wireshark或tcpdump查看
#   make run SHARE=目录  在Astra里用 tftp 10.0.2.2 文件名 下载这个目录里的文件
#   默认将宿主机 127.0.0.1 的 TCP 8000~8079 转到 Astra 同号端口 (httpd 8000, code 8001)
#   10.0.2.100的7号端口是回显服务 (QEMU对每个连接运行一次cat), 供test_22使用, 不需要宿主机能上网
NET ?= 1
SHARE ?= $(SYSROOT)/home/demo
ifneq ($(NET),0)
NETDEV = user,id=net0,tftp=$(SHARE),guestfwd=tcp:10.0.2.100:7-cmd:cat
# 自动测试可覆盖整组规则, 避免与交互实例争用端口
HOST_RULES ?= $(foreach p,$(shell seq 8000 8079),hostfwd=tcp:127.0.0.1:$(p)-:$(p))
comma := ,
empty :=
space := $(empty) $(empty)
NETDEV := $(NETDEV)$(if $(strip $(HOST_RULES)),$(comma)$(subst $(space),$(comma),$(strip $(HOST_RULES))))
QEMUOPTS += -netdev $(NETDEV) -device virtio-net-device,netdev=net0,bus=virtio-mmio-bus.1
ifeq ($(PCAP),1)
QEMUOPTS += -object filter-dump,id=dump0,netdev=net0,file=target/net.pcap
endif
endif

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
MKFS_FILES =
else
DISK_ELF = $(filter $(TARGET)/user/$(1)/%, $(USER_PROG_ELF))
MKFS_FILES = -d bin $(call DISK_ELF,bin) -d sbin $(call DISK_ELF,sbin) -d test $(call DISK_ELF,test)
MKFS_FILES += -d usr/bin $(call DISK_ELF,usr.bin) $(GCC_ELF) $(PY_ELF)
MKFS_FILES += -d usr/include $(DISK_INCLUDE) -d usr/lib $(DISK_LIB)
MKFS_FILES += $(if $(DISK_HOME),-d home $(DISK_HOME)) $(if $(DISK_DEMO),-d home/demo $(DISK_DEMO)) $(if $(DISK_GCCTEST),-d test/gcctest $(DISK_GCCTEST))
MKFS_FILES += -d test/ref $(DEMO_REF)
MKFS_FILES += -d usr/lib/python $(DISK_PYLIB) -d usr/share/code $(DISK_CODE) -d test/pytest $(DISK_PYTEST)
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

# Rust模块 (Astra拓展, 源码在src/kernel/rust)
# cargo把它编译成no_std静态库libastra_rs.a, 与C的目标文件一起链接进kernel.elf
#   make run           默认RUST=1, 需要Rust工具链和riscv64gc-unknown-none-elf目标
#   make run RUST=0    不编译Rust, 内核完全由C构成 (没有Rust工具链的环境可以用它)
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

# 调试相关配置
GDBPORT = $(shell expr `id -u` % 5000 + 25000)  # 动态计算GDB端口号
# 根据QEMU版本选择合适的GDB调试参数
QEMUGDB = $(shell if $(QEMU) -help | grep -q '^-gdb'; \
	then echo "-gdb tcp::$(GDBPORT)"; \
	else echo "-s -p $(GDBPORT)"; fi)

# 引入编译器生成的依赖文件(.d)
# CFLAGS中的-MD会为每个.o生成同名的.d文件, 里面记录了该目标文件依赖的所有头文件
# 不引入它们的话, 修改头文件(例如timer/type.h中的INTERVAL)不会触发重新编译
-include $(KernelOBJ:.o=.d) $(UserOBJ:.o=.d) $(USER_LIB_OBJ:.o=.d) $(USER_HTTP_OBJ:.o=.d) $(USER_WSTERM_OBJ:.o=.d) $(USER_PROG_OBJ:.o=.d) $(GCC_OBJ:.o=.d) $(PY_OBJ:.o=.d)

.PHONY: cr
cr:
	$(MAKE) clean
	$(MAKE) run

# 生成GDB初始化文件
.gdbinit: .gdbinit.tmpl-riscv
	sed "s/:1234/:$(GDBPORT)/" < $^ > $@

# 运行目标：先构建再启动QEMU
.PHONY: build run run-keep disk debug clean fsck
ifeq ($(PLATFORM),qemu)
run: build $(MKFS)
	$(MKFS) $(DISKIMG) $(MKFS_FILES)
	$(QEMU) $(QEMUOPTS)

# 只生成磁盘映像, 不启动 (scripts/crashtest.sh 使用)
disk: build $(MKFS)
	$(MKFS) $(DISKIMG) $(MKFS_FILES)

# 用上一次的磁盘映像启动 (不重新生成): 检查重启后文件是否还在、日志是否被重放
run-keep: build
	@test -f $(DISKIMG) || { echo "no $(DISKIMG): run 'make run' first"; exit 1; }
	$(QEMU) $(QEMUOPTS)

# 调试目标：启动带GDB调试的QEMU
debug: $(ELFKernel) $(MKFS) $(USER_PROG_ELF) $(GCC_ELF) $(PY_ELF) $(DEMO_REF) .gdbinit
	$(MKFS) $(DISKIMG) $(MKFS_FILES)
	$(QEMU) $(QEMUOPTS) -S $(QEMUGDB)
else
run run-keep debug:
	@echo "PLATFORM=vf2: use U-Boot booti"
	@exit 1
endif

# 构建目标：创建输出目录并编译内核
build: $(TARGET) $(ELFKernel) $(MKFS) $(FSCK) $(USER_PROG_ELF) $(GCC_ELF) $(PY_ELF) $(DEMO_REF)
ifeq ($(PLATFORM),vf2)
build: $(NakedKernel)
endif

# 创建输出目录结构（如果不存在）
.PHONY: $(TARGET)
$(TARGET):
	@mkdir -p $(TARGET)/kernel
	@mkdir -p $(TARGET)/kernel/arch
	@mkdir -p $(TARGET)/kernel/boot
	@mkdir -p $(TARGET)/kernel/lock
	@mkdir -p $(TARGET)/kernel/lib
	@mkdir -p $(TARGET)/kernel/mem
	@mkdir -p $(TARGET)/kernel/trap
	@mkdir -p $(TARGET)/kernel/proc
	@mkdir -p $(TARGET)/kernel/fs
	@mkdir -p $(TARGET)/kernel/net
	@mkdir -p $(TARGET)/kernel/syscall
	@mkdir -p $(addprefix $(TARGET)/user/, lib bin sbin usr.bin test gcc python)
	@mkdir -p $(TARGET)/mkfs

# 编译规则：将汇编文件(.S)编译为目标文件(.o)
$(TARGET)/kernel/%.o: $(KernelPath)/%.S | $(TARGET)
	$(CC) $(CFLAGS) -c -o $@ $<

# 编译规则：将C文件(.c)编译为目标文件(.o)
$(TARGET)/kernel/%.o: $(KernelPath)/%.c | $(TARGET)
	$(CC) $(CFLAGS) -c -o $@ $<

# 编译用户态程序 (公共头文件在src/user/lib)
$(TARGET)/user/%.o: CFLAGS += -I$(UserPath)/lib
$(TARGET)/user/%.o: $(UserPath)/%.c | $(TARGET)
	$(CC) $(CFLAGS) -c -o $@ $<

# 链接生成用户程序ELF (main位于USER_BASE, 由user.ld保证)
$(ELFUser): $(UserOBJ) $(USER_LD)
	$(LD) $(LDFLAGS) -T $(USER_LD) $(UserOBJ) -o $@

# 转换成平坦二进制映像: 第一个字节就是USER_BASE处的指令
$(NakedUser): $(ELFUser)
	$(OBJCOPY) -O binary $< $@

# 转换成内核可以直接使用的数组
$(InitcodeHeader): $(NakedUser)
	xxd -i $< | sed 's/target_$(PLATFORM)_user_initcode_bin/target_user_initcode/g' > $@

# 链接用户程序ELF (main位于USER_BASE, 由user_test.ld保证)
$(TARGET)/user/%.elf: $(TARGET)/user/%.o $(USER_LIB_OBJ) $(USER_TEST_LD)
	$(LD) $(LDFLAGS) -s -T $(USER_TEST_LD) $< $(EXTRA_OBJ) $(USER_LIB_OBJ) -o $@
$(USER_HTTP_ELF): $(USER_HTTP_OBJ)
$(USER_HTTP_ELF): EXTRA_OBJ = $(USER_HTTP_OBJ)
$(TARGET)/user/usr.bin/code.elf: $(USER_WSTERM_OBJ)
$(TARGET)/user/usr.bin/code.elf: EXTRA_OBJ = $(USER_HTTP_OBJ) $(USER_WSTERM_OBJ)

# 链接gcc: 多个目标文件 + 用户库 (同样使用user_test.ld)
$(GCC_ELF): $(GCC_OBJ) $(USER_LIB_OBJ) $(USER_TEST_LD)
	$(LD) $(LDFLAGS) -s -T $(USER_TEST_LD) $(GCC_OBJ) $(USER_LIB_OBJ) -o $@

# 解释器: 用-O2编译 (它的速度直接决定Python程序的速度); 允许把不同类型的指针互相转换
# -ffp-contract=off: riscv有乘加指令, 合并后的舍入次数不同, 会破坏fmath.c里的误差计算
$(PY_OBJ): CFLAGS += -O2 -fomit-frame-pointer -fno-strict-aliasing -fwrapv -ffp-contract=off -DPY_LIB='"/usr/lib/python"'
$(PY_ELF): $(PY_OBJ) $(USER_LIB_OBJ) $(USER_TEST_LD)
	$(LD) $(LDFLAGS) -s -T $(USER_TEST_LD) $(PY_OBJ) $(USER_LIB_OBJ) -o $@

# 宿主机版本的python: make python-host 之后可以在Linux上运行 target/qemu/host/python
# make python-check: 用宿主机的CPython (3.10) 检查每个测试程序的输出与预期输出相同
.PHONY: python-host python-check
python-host: $(HOST_PY)
$(HOST_PY): $(PY_C) $(wildcard $(PYPath)/*.h)
	@mkdir -p $(dir $@)
	gcc -std=gnu11 -Wall -Werror -g -O2 -fno-strict-aliasing -fwrapv -fno-builtin -DPY_HOST -DPY_LIB='"$(abspath $(SYSROOT)/usr/lib/python)"' -o $@ $(PY_C)
python-check: $(HOST_PY)
	scripts/pycheck.sh $(HOST_PY)

# 宿主机版本的gcc: make gcc-host 之后可以在Linux上运行
#   target/qemu/host/gcc --sysroot=src/user/sysroot hello.c -o hello
.PHONY: gcc-host
gcc-host: $(HOST_GCC)
$(HOST_GCC): $(GCC_C) $(wildcard $(GCCPath)/*.h)
	@mkdir -p $(dir $@)
	gcc -std=gnu11 -Wall -Werror -g -O1 -DGCC_HOST -o $@ $(GCC_C)

# /home/demo程序的参照版本: <sys/stat.h>这样的头文件在sysroot里存放为sys_stat.h, 这里生成转发用的头文件
REF_SYS_H = $(REF_INC)/sys/stat.h $(REF_INC)/sys/wait.h
$(REF_SYS_H): $(REF_INC)/sys/%.h:
	@mkdir -p $(dir $@)
	@echo "#include <sys_$*.h>" > $@

$(TARGET)/ref/%.ref: $(SYSROOT)/home/demo/%.c $(DISK_LIB) $(DISK_INCLUDE) $(REF_SYS_H) $(USER_TEST_LD)
	@mkdir -p $(dir $@)
	$(CC) $(REF_CFLAGS) -T $(USER_TEST_LD) -e _start -s $(SYSROOT)/usr/lib/crt0.s $< $(SYSROOT)/usr/lib/libc.c $(if $(filter $*,$(REF_LIBM)),$(SYSROOT)/usr/lib/libm.c) -o $@

# 汇编器交叉验证: 与GNU as逐字节比较 (需要宿主机的python3和riscv64 binutils)
.PHONY: gcc-asmcheck
gcc-asmcheck: $(HOST_GCC)
	sh $(GCCPath)/asmcheck.sh $(HOST_GCC) $(TARGET)/host/asmcheck

# C库的浮点部分: printf、strtod与glibc逐字节比较, 数学函数的误差不超过1 ulp (只需要宿主机的gcc)
.PHONY: libm-check
libm-check: $(REF_SYS_H)
	sh $(GCCPath)/floatcheck.sh $(SYSROOT) $(REF_INC) $(TARGET)/host/floatcheck

# proc.c会#include initcode.h, 因此它必须等待initcode生成完毕
$(TARGET)/kernel/proc/proc.o: $(InitcodeHeader)

# 不使用CFLAGS中的-MD，避免生成的依赖覆盖源链接脚本。
$(KERNEL_LD): kernel.ld | $(TARGET)
	$(CC) -E -P -x c $(if $(filter vf2,$(PLATFORM)),-DVISIONFIVE2) $< -o $@

$(NakedKernel): $(ELFKernel)
	$(OBJCOPY) -O binary $< $@

# 编译Rust静态库: 每次都交给cargo, 由它自己判断是否需要重新编译 (源码没变时几乎不耗时)
# 目标目录放在target/下, make clean会一并清理; .cargo/config.toml指定了目标平台和编译参数
.PHONY: rustlib
rustlib: | $(TARGET)
	cd $(RustPath) && $(CARGO) build --release --target $(RUST_TARGET) --target-dir $(abspath $(TARGET)/rust)

$(RustLib): rustlib

# 链接生成内核ELF文件 (RUST=1时把libastra_rs.a放在C目标文件之后, ld只取用到的部分)
# --gc-sections: Rust的core库按函数分节, 丢掉没有被引用的节(例如浮点数格式化), 内核体积大幅减小
KERNEL_LDFLAGS = $(LDFLAGS) --gc-sections
$(ELFKernel): $(KernelOBJ) $(KernelLIB) $(KERNEL_LD)
	$(LD) $(KERNEL_LDFLAGS) -T $(KERNEL_LD) $(KernelOBJ) $(KernelLIB) -o $@

# 构建mkfs (它运行在宿主机Linux上, 不是我们的内核, 因此使用宿主机的gcc)
$(MKFS): $(MKFSPath)/mkfs.c $(MKFSPath)/mkfs.h | $(TARGET)
	gcc -std=gnu11 -Wall -Werror -I. -o $@ $<

# 检查磁盘映像: make fsck (默认检查上一次运行的磁盘)
$(FSCK): $(MKFSPath)/fsck.c $(MKFSPath)/mkfs.h | $(TARGET)
	gcc -std=gnu11 -Wall -Werror -I. -o $@ $<

fsck: $(FSCK)
	$(FSCK) $(DISKIMG)

# 自动化测试 (日志保存在test-logs/下, 详见docs/testing.md); 它们会反复make clean, 运行时不要同时在这个目录里构建
#   make test [RUST=0] [FSLOG=0] [TESTS="9 15"]   回归: 依次运行src/user/test下全部的test_N
#   make labtest                                 lab7/lab8的测试(TEST=1~7)与scripts/expected下的标准输出比对
#   make crashtest [ALL=1]                       断电实验 (默认每隔5次写盘取一个断电点, ALL=1时取全部)
#   make jobtest                                 作业控制的按键测试 (Ctrl-Z、jobs、fg、bg, 拓展十一)
#   make panictest                               内核panic: 停下所有核、打印调用栈
#   make nettest                                 宿主机与Astra之间的TCP: wget、httpd (需要python3与curl)
#   make codetest                                浏览器编辑器code的服务端与网页终端 (同上)
.PHONY: test labtest crashtest jobtest panictest nettest codetest
test:
	scripts/regress.sh $(if $(filter command line,$(origin RUST)),RUST=$(RUST)) $(if $(filter command line,$(origin FSLOG)),FSLOG=$(FSLOG))
labtest:
	scripts/labtest.sh
crashtest:
	STEP=$(if $(filter 1,$(ALL)),1,5) scripts/crashtest.sh 1 test-logs/crashtest
jobtest:
	scripts/jobctl.sh test-logs/jobctl.log
panictest:
	scripts/panictest.sh test-logs/panic
nettest:
	scripts/nettest.sh
codetest:
	scripts/codetest.sh

# 清理目标：删除输出目录
clean:
	rm -rf target
