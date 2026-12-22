# 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。本项目在框架基础上增加了 Rust 链接、用户程序与磁盘映像、回归测试、对照开关等目标。
# 按内容分为几个文件: 本文件是平台、路径、内核的构建与启动; 其余在mk/下
#   mk/options.mk  构建选项 (PROG、TEST、RUST、FSLOG等)
#   mk/user.mk     用户程序与磁盘内容
#   mk/qemu.mk     QEMU的参数 (磁盘、网卡、端口转发)
#   mk/test.mk     自动化测试与演示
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
KernelOBJ = $(patsubst $(KernelPath)/%.S, $(TARGET)/kernel/%.o, $(filter %.S, $(KernelSourceFile)))
KernelOBJ += $(patsubst $(KernelPath)/%.c, $(TARGET)/kernel/%.o, $(filter %.c, $(KernelSourceFile)))

include mk/options.mk
include mk/user.mk
include mk/qemu.mk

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
debug: $(ELFKernel) $(MKFS) $(USER_PROG_ELF) $(GCC_ELF) $(PY_ELF) $(DEMO_REF) $(ASTRACODE_CONF) .gdbinit
	$(MKFS) $(DISKIMG) $(MKFS_FILES)
	$(QEMU) $(QEMUOPTS) -S $(QEMUGDB)
else
run run-keep debug:
	@echo "PLATFORM=vf2: use U-Boot booti"
	@exit 1
endif

# 构建目标：创建输出目录并编译内核
build: $(TARGET) $(ELFKernel) $(MKFS) $(FSCK) $(USER_PROG_ELF) $(GCC_ELF) $(PY_ELF) $(DEMO_REF) $(ASTRACODE_CONF)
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
	@command -v $(CARGO) > /dev/null || { echo "cargo not found: install Rust (https://rustup.rs), or build without it: make clean && make run RUST=0"; exit 1; }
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

include mk/test.mk

# 清理目标：删除输出目录
clean:
	rm -rf target
