# 来源: ECNU-OSLAB-2026 课程框架的 Makefile，本项目拆分并扩充，GPL v2。
# QEMU: 机器配置、虚拟网卡与端口转发、gdb参数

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

# 调试相关配置
GDBPORT = $(shell expr `id -u` % 5000 + 25000)  # 动态计算GDB端口号
# 根据QEMU版本选择合适的GDB调试参数
QEMUGDB = $(shell if $(QEMU) -help | grep -q '^-gdb'; \
	then echo "-gdb tcp::$(GDBPORT)"; \
	else echo "-s -p $(GDBPORT)"; fi)
