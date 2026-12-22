# 来源: ECNU-OSLAB-2026 课程框架的 Makefile，本项目拆分并扩充，GPL v2。
# 用户程序: 源码清单、磁盘上的文件、编译与链接规则, 以及宿主机版本的gcc、python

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
# json.c只供astracode使用
USER_JSON_OBJ = $(TARGET)/user/lib/json.o
USER_PROG_C = $(foreach d, bin sbin usr.bin test, $(wildcard $(UserPath)/$(d)/*.c))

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
# 对话式编程助手astracode的配置, 放在/etc。没有astracode.conf时由模板(只有键, 没有值)复制得到;
# 它含有密钥, 不提交到git, make clean也不删除。测试可以用 ASTRACODE_CONF=其他目录/astracode.conf 指定另一份
ASTRACODE_CONF ?= $(SYSROOT)/etc/astracode.conf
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

# 磁盘映像的内容 (mkfs的参数); lab7/lab8的测试使用空磁盘
ifneq ($(TEST),0)
MKFS_FILES =
else
DISK_ELF = $(filter $(TARGET)/user/$(1)/%, $(USER_PROG_ELF))
MKFS_FILES = -d bin $(call DISK_ELF,bin) -d sbin $(call DISK_ELF,sbin) -d test $(call DISK_ELF,test)
MKFS_FILES += -d usr/bin $(call DISK_ELF,usr.bin) $(GCC_ELF) $(PY_ELF)
MKFS_FILES += -d usr/include $(DISK_INCLUDE) -d usr/lib $(DISK_LIB)
MKFS_FILES += $(if $(DISK_HOME),-d home $(DISK_HOME)) $(if $(DISK_DEMO),-d home/demo $(DISK_DEMO)) $(if $(DISK_GCCTEST),-d test/gcctest $(DISK_GCCTEST))
MKFS_FILES += -d test/ref $(DEMO_REF)
MKFS_FILES += -d usr/lib/python $(DISK_PYLIB) -d usr/share/code $(DISK_CODE) -d test/pytest $(DISK_PYTEST)
MKFS_FILES += -d etc $(ASTRACODE_CONF)
endif

$(ASTRACODE_CONF):
	cp $(SYSROOT)/etc/astracode.conf.example $@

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
	xxd -i $< | sed 's/[A-Za-z0-9_]*_user_initcode_bin/target_user_initcode/g' > $@

# 链接用户程序ELF (main位于USER_BASE, 由user_test.ld保证)
$(TARGET)/user/%.elf: $(TARGET)/user/%.o $(USER_LIB_OBJ) $(USER_TEST_LD)
	$(LD) $(LDFLAGS) -s -T $(USER_TEST_LD) $< $(EXTRA_OBJ) $(USER_LIB_OBJ) -o $@
$(USER_HTTP_ELF): $(USER_HTTP_OBJ)
$(USER_HTTP_ELF): EXTRA_OBJ = $(USER_HTTP_OBJ)
$(TARGET)/user/usr.bin/code.elf: $(USER_WSTERM_OBJ)
$(TARGET)/user/usr.bin/code.elf: EXTRA_OBJ = $(USER_HTTP_OBJ) $(USER_WSTERM_OBJ)

$(TARGET)/user/usr.bin/astracode.elf: $(USER_JSON_OBJ)
$(TARGET)/user/usr.bin/astracode.elf: EXTRA_OBJ = $(USER_JSON_OBJ)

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
