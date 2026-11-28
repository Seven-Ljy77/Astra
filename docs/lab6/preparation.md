# Lab6 起始状态与同步记录

本次同步仅提供接口、数据结构、新函数框架和测试入口，未实现 Lab6 核心功能。

## 已同步

- proc/lock/trap 的新增接口，进程状态与睡眠锁数据结构。
- Lab6 标准系统调用编号 1～10、分发表及新服务空框架。
- Astra 旧 copyin/copyout/copyinstr 测试服务保留，兼容编号为 11～13，内核和用户头文件一致。旧二进制需重新编译。
- sleeplock.c 空框架、sleep-timer.yaml 契约模板和 lab6.yaml 阶段说明。
- initcode.c 切换为教师 Lab6 测试；原版本保存在 initcode-lab5.c.txt。

## 开始实现的位置

1. proc.c：目前仍保留旧 static proc_t proczero 和首进程路径。改造为进程表与 proczero 指针，完成初始化、分配、回收及 proc_return。教师 alloc_pid 与新函数空框架已加入；proc_pgtbl_init 原实现保留。
2. kvm.c：将单个内核栈映射扩展为每个进程槽独立内核栈。
3. proc.c/main.c：改造 proc_make_first 并接入初始化、每核 scheduler；现有 main 初始化逻辑尚未切换，避免用空调度器替换旧流程。
4. proc.c/trap：完成调度、抢占、生命周期、睡眠与唤醒。
5. timer.c/sleeplock.c/sysfunc.c：完成等待、睡眠锁和新系统调用。已有函数体不变。

TODO 函数为空框架，当前不能预期 Lab6 测试通过；新增有返回值的空函数也可能产生编译警告。不得将本次准备视为构建或运行成功。

## 教师规格冲突

现有 spec 中已填写的契约全部保留。teacher-spec/ 保存教师 Lab6 的 design 和变化模块模板，供逐项合并，尚不是活动规格。

- process.yaml 的 EMBRYO/NPROC 等描述与 C 头文件的五状态/N_PROC 不一致，先辨明需求再修改。
- syscall.yaml 的旧编号与 Lab6 C 头文件不一致，以成组同步的 Lab6 头文件为本次 ABI 基线。
- mem/method.h 的教师 void 返回类型与现有实现不匹配，保留 Astra 原声明。
- 教师 main.c 未接入调度器，不能直接当作完成品覆盖。
- 教师规格提到支持 1/2 hart，但当前 Astra 构建配置仍限制 2 hart；未擅自修改已有工具链配置。

未替换内存管理、自旋锁、打印、串口、启动与汇编实现，未修改仓库 README、教师说明、图片及既有报告。proc/type.h 显式包含 lock/type.h，确保新增 spinlock_t 的类型依赖完整。

## 验证范围

静态检查确认保护文件哈希不变、内核与用户调用编号一致且不重复、新框架无重复函数定义。当前会话 WSL 命令返回 E_ACCESSDENIED，Windows 未发现 make/RISC-V 编译器，因此未进行构建及 QEMU 验证。
