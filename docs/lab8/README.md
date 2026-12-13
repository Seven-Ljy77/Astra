# Lab 8：文件系统之数据组织与层次结构

这次实验在 Lab7 的块读写、缓冲系统和 bitmap 之上做两层抽象。inode 把若干离散的 block 组织成一段连续的数据，dentry 把名字映射到 inode，再由多级目录组成路径。

说明：本次的框架同步、代码实现、测试和本报告是我委托 Claude Code 完成的。下面记录的是实际做过的改动、设计时的考虑和实际运行得到的终端输出。运行环境是 WSL 中的 QEMU virt（2 hart）。开发板不在手边，VisionFive2 部分只做了编译链接检查。

## 1. 同步框架

从教师仓库 `lab8` 分支同步了 `README-teacher.md`、`picture/`、`inode.c` 和 `dentry.c` 骨架、新的 `type.h`、`mkfs` 以及 `strlen`。`method.h` 中有我在 Lab7 加的 `buffer_is_held()`，所以只插入教师新增的声明，没有整文件覆盖。Lab7 的图片中已不再被引用的几张一并删除。

新版 `mkfs` 不再只是清零磁盘，它会预置根目录（inode 0，占数据块 1067）以及 `ABCD.txt`（inode 1，5200 字节）和 `abcd.txt`（inode 2，13000 字节）。先读懂它很有用：后面测试里看到的块号和大小都能从这里推出来。

## 2. 先补上 Lab7 遗留的平台问题

Lab7 中我把缓冲层和中断处理直接写成了 virtio。VisionFive2 上没有 virtio 磁盘，应该使用教师提供的 SD 卡驱动。两套驱动接口一致，于是在 `fs/mod.h` 里按 `VISIONFIVE2` 定义一组名字：

| 名字 | QEMU | VisionFive2 |
| --- | --- | --- |
| `disk_init` / `disk_rw` / `disk_intr` | `virtio_disk_*` | `sdio_disk_*` |
| `DISK_BASE` | `VIRTIO_BASE` | `SDIO_BASE` |
| `DISK_IRQ` | 1 | 75 |

`main.c`、`kvm.c`、`plic.c`、`trap_kernel.c` 和 `buf.c` 只使用这组名字。75 号中断超过了第一个 32 位使能字，`plic_inithart()` 里按 `IRQ / 32` 找字下标，可以直接覆盖。

## 3. inode 缓存与生命周期

内存中的 `inode_t` 比磁盘上多了 `ref`、`inode_num`、`valid_info` 和睡眠锁。分工是：`lk_inode_cache` 保护“哪个槽位代表哪个 inode、有几个人在用”，每个 inode 的睡眠锁保护磁盘内容的副本。

- `inode_get()` 只在 `ref > 0` 的槽位里匹配 `inode_num`。`ref == 0` 的槽位内容视为过期，重新占用时把 `valid_info` 置为 false，真正读盘推迟到 `inode_lock()`。
- `inode_create()` 先从 bitmap 取号，再持锁填写 `nlink = 1`、`size = 0` 并立即写盘。
- `inode_put()` 在“自己是最后一个引用、信息有效、`nlink == 0`”时删除 inode。此时没有别人能持有它的睡眠锁，所以可以在自旋锁内先把睡眠锁拿到手（不会睡眠），放掉自旋锁后再做耗时的删除。
- `inode_delete()` 先释放数据块、清空磁盘上的 inode，最后才释放 bitmap 位，避免序号在清理完成前被别人申请走。

测试 2 有一个细节：`ip_1` 被 put 之后，读大文件时仍在使用 `ip_1`。参考输出能读到数据，是因为 `ip_2` 复用了同一个缓存槽位。`inode_get()` 总是取第一个空闲槽位，行为与之一致。这是测试代码本身的写法，正常代码不应在 put 之后继续使用指针。

## 4. 索引树

`index[13]` 分三段：10 项直接映射（40 KiB），2 项一级间接（8 MiB），1 项二级间接（4 GiB）。一个索引块能放 1024 个块号。

查找和分配合并成一个递归函数 `walk_index(slot, level, offset)`：`*slot` 为 0 就申请一个块；`level > 0` 时读出索引块，算出下标后递归；只有表项发生变化才把索引块写回。`locate_or_add_block()` 只需判断逻辑块号落在哪一段。释放用 `__free_data_blocks()` 做同样形状的递归，遇到 0 说明到了文件末尾。

需要注意清零。bitmap 分配到的块可能带着旧内容，索引块和目录块用“0 代表空”，必须清零；普通数据块不用，因为文件没有空洞，`size` 之后的内容读不到。

`inode_read_data()` 把长度截断到 `size`。`inode_write_data()` 不允许从 `size` 之后开始写，逐块经缓冲区拷贝并写盘，最后更新 `size` 写回 inode。

测试 2 要写约 4.3 万个块，而每次分配都从 bitmap 开头扫描。我在扫描时跳过值为 `0xFF` 的整字节。整个测试 2 实测约 31 秒。

## 5. 目录项与路径

目录只使用 `index[0]` 一个块，可放 64 个目录项，`name[0] == 0` 表示空槽。删除会留下空洞，所以目录的 `size` 记录的是有效目录项的总字节数，查找时必须扫描整个块。

- `dentry_create()` 拒绝空名、超长名和重名；第一次创建时才申请目录块。成功后返回块内偏移。
- `dentry_delete()` 拒绝删除 `.` 和 `..`。它只移除名字，不修改目标 inode 的 `nlink`。
- 两者改变 `size` 后自己写回目录 inode。

`__path_to_inode()` 从根节点逐级向下：锁住当前目录，查到子节点后先 `inode_get()` 拿到引用，再解锁并释放当前节点。任何时刻最多持有一把 inode 锁，路径里出现 `.` 或 `..` 时不会自己把自己锁死。查父节点时，在剩余路径为空的那一级提前返回；根目录没有父节点，返回 NULL。

## 6. 测试入口

教师要求把测试代码放在 `fs_init()` 末尾。四个用例分别放进 `fs_test_1()` 到 `fs_test_4()`，用 `FS_TEST` 选择：

```bash
make FS_TEST=1
```

直接 `make` 时不运行任何测试，只打印磁盘布局。`initcode.c` 按教师版本改为空循环。

## 7. 测试结果

以下是终端中从 `test begin` 开始的输出。四组都与 `picture/` 中的参考图一致。

### 测试 1：inode 的访问、创建与删除

```text
============= test begin =============

inode root:
ref = 1, inode_num = 0, valid_info = 1
type = DIR, major = 1, minor = 1, nlink = 1, size = 256
index_list = [ 1067 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode bitmap alloced bits:
0 1 2 over!

inode dir:
ref = 1, inode_num = 3, valid_info = 1
type = DIR, major = 1, minor = 1, nlink = 1, size = 0
index_list = [ 0 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode data:
ref = 2, inode_num = 4, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 0
index_list = [ 0 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode bitmap alloced bits:
0 1 2 3 4 over!

inode bitmap alloced bits:
0 1 2 4 over!

inode bitmap alloced bits:
0 1 2 over!

============= test end =============
```

新建的两个 inode 拿到 3、4 号。`ip_2` 被 `dup` 过一次，第一次 put 后引用仍为 1，所以第三次查看 bitmap 时只少了 3 号；第二次 put 后 4 号才被回收。

### 测试 2：读写 inode 管理的数据

```text
============= test begin =============

inode small_data:
ref = 1, inode_num = 3, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 0
index_list = [ 0 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

writing data...

inode small_data:
ref = 1, inode_num = 3, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 16000
index_list = [ 1074 1075 1076 1077 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

read data: 1 2 3 4 5 6 7 8 9 0

inode big_data:
ref = 1, inode_num = 3, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 0
index_list = [ 0 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

writing data...

inode big_data:
ref = 1, inode_num = 3, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 174940000
index_list = [ 1074 1075 1076 1077 1078 1079 1080 1081 1082 1083 ] [ 1084 2109 ] [ 3134 ]

read data: GHABCDEF
============= test end =============
```

小文件占 1074～1077 共 4 个块（16000 字节）。大文件写到 174940000 字节：直接映射用 1074～1083，一级间接的两个索引块是 1084 和 2109（相隔 1025，即 1 个索引块加 1024 个数据块），二级间接的根是 3134。末尾 8 字节读出 `GHABCDEF`。

### 测试 3：目录项的查找、创建与删除

```text
============= test begin =============

inode_num = 0, dentries:
dentry: offset = 0, inode_num = 0, name = .
dentry: offset = 64, inode_num = 0, name = ..
dentry: offset = 128, inode_num = 1, name = ABCD.txt
dentry: offset = 192, inode_num = 2, name = abcd.txt

inode ABCD.txt:
ref = 1, inode_num = 1, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 5200
index_list = [ 1068 1069 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode abcd.txt:
ref = 1, inode_num = 2, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 13000
index_list = [ 1070 1071 1072 1073 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode root:
ref = 2, inode_num = 0, valid_info = 1
type = DIR, major = 1, minor = 1, nlink = 1, size = 256
index_list = [ 1067 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]


read data: ABCDEFGHI
read data: abcdefghi

new dentry offset = 256
new dentry inode_num = 3

inode_num = 0, dentries:
dentry: offset = 0, inode_num = 0, name = .
dentry: offset = 64, inode_num = 0, name = ..
dentry: offset = 128, inode_num = 1, name = ABCD.txt
dentry: offset = 192, inode_num = 2, name = abcd.txt
dentry: offset = 256, inode_num = 3, name = new_dir

inode_num = 0, dentries:
dentry: offset = 0, inode_num = 0, name = .
dentry: offset = 64, inode_num = 0, name = ..
dentry: offset = 128, inode_num = 1, name = ABCD.txt
dentry: offset = 192, inode_num = 2, name = abcd.txt

============= test end =============
```

### 测试 4：路径解析

```text
============= test begin =============

get a name = file.txt

inode file.txt:
ref = 1, inode_num = 5, valid_info = 1
type = DATA, major = 1, minor = 1, nlink = 1, size = 22
index_list = [ 1076 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

inode aaabb:
ref = 1, inode_num = 4, valid_info = 1
type = DIR, major = 1, minor = 1, nlink = 1, size = 64
index_list = [ 1075 0 0 0 0 0 0 0 0 0 ] [ 0 0 ] [ 0 ]

read data: This is file context!

============= test end =============
```

`///AABBC///aaabb/file.txt` 中多余的 `/` 被跳过，父节点为 `aaabb`，末级名字为 `file.txt`。

## 8. 补充检查

教师用例没有覆盖异常路径和跨级删除，我在临时副本中另写了一组断言，全部通过（这段代码没有提交）：

- 相对路径、不存在的路径、把普通文件当目录、求根目录的父节点都返回 NULL。
- `/./../.` 解析回根节点。
- 重名、空名、超长名无法创建；`.` 无法删除。
- 根目录放满 64 项后创建失败，删掉一项后能在原槽位重新创建。
- 写一个超过一级间接范围的文件再删除，data bitmap 只剩 mkfs 预置的 1067～1073，inode bitmap 只剩 0～2。

Lab7 的 bitmap 和缓冲测试程序重新运行过，行为正常（磁盘上现在多了预置文件，所以分配到的起始块号和 inode 号相应后移）。

## 9. 开发板编译

`make build PLATFORM=vf2` 在教师框架状态下本身无法通过，因为 `KERNEL_BASE`、`UART_IRQ`、`NCPU`、`PLIC_SCONTEXT`、`INTERVAL` 等板级常量留给学生查手册填写。我在临时副本里填入占位值后完整编译链接通过，说明本次代码没有引入 vf2 下的编译错误。占位值没有提交，也不能当作正确的板级参数。

上板前还有一件事要确认：教师的 SD 卡驱动从卡的 0 号扇区开始读写，没有分区偏移。如果直接用启动卡，写超级块区域或测试块会破坏分区表和启动分区。

## 10. 已知限制

- 教师 `mkfs.c` 的 32 位偏移溢出仍在，`disk.img` 实际为 4 GiB。本次测试最多用到约 4.4 万个块，不受影响。
- 目录固定一个块，最多 64 项。
- 没有测试多个进程同时操作同一个 inode 或目录，也没有测试磁盘和 inode 缓存耗尽。
