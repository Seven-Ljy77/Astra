> [← 上一章](05-rust-build.md) · [文档索引](../README.md) · [下一章 →](07-signal.md)

# 6 Rust 模块（二）：ELF 解析

## 6.1 基础版本的逻辑与问题

`exec` 的流程（`src/kernel/proc/exec.c`）是：读 ELF 头 → 逐个读程序头 → 对每个 LOAD 段增长用户堆并映射页面 → 从文件读入段内容 → 准备用户栈。基础版本的 C 代码把「解析、校验文件头」和「读文件、改页表」混在一起，校验也不完整：

- ELF 头只检查了魔数和程序头大小，没有检查位数（class）、字节序、文件类型、机器类型。
- `prepare_heap` 用 `uint32 off` 遍历程序头表，而 `ph_off` 是 64 位，会被截断；`load_segment` 也把 64 位的段偏移截断成 `uint32`。
- 检查了段偏移加长度是否溢出，但没有检查段内容是否在文件内。`load_segment` 读不够字节时直接 `panic`，**一个被截断的可执行文件就能让内核停机**。
- 没有检查入口地址是否落在可执行段里，也没有要求至少有一个 LOAD 段。

这些都是「用不可信输入里的数字做偏移、长度、地址运算」的问题，C 里每一处都要手写检查，漏一处就是漏洞。这正是 Rust 擅长的部分。

## 6.2 分工

```
proc_exec (C)
  ├─ 读文件开头至多 4KB 到一个内核页 ──► rs_elf_parse (Rust)：校验 + 解析，输出段表 elf_image_t
  │                                        失败返回错误码，C 打印原因并让 exec 返回 -1
  ├─ prepare_heap_rs (C)：按段表增长堆、映射页面、读入段内容
  └─ prepare_stack (C)：不变
```

- **Rust 只做纯计算**：输入是一段字节和文件大小，输出是一张已经验证过的段表。它不碰 inode、页表和锁，所以可以在宿主机上做单元测试。
- **C 只做 I/O 和页表**：拿到的段表已经保证地址页对齐、递增不重叠、段内容完整地在文件内，`load_segment` 不会再读不够。
- `RUST=0` 时仍然编译 C 的解析代码，作为对照。C 版只修了安全问题（见下），格式层面的完整校验是 Rust 版独有的。
- **C 侧的安全修复（两种构建都受益）**：`load_segment` 先检查段内容是否完整地在文件内（在 64 位上比较），读不够时返回错误、让 exec 失败，不再 `panic`。Rust 路径下这一步按理不会失败，仍然检查返回值，作为纵深防御。`RUST=0` 的 C 解析器另外改为：程序头表必须完整地在文件内，遍历偏移用 64 位，不再截断成 `uint32`。

## 6.3 接口

C 与 Rust 共用的结构体在 `src/kernel/rust/mod.h` 和 `elf.rs` 中各定义一次，两边都有大小断言（C 的 `_Static_assert`、Rust 的 `const assert!`），布局不一致时编译失败。

```c
typedef struct elf_seg {
    uint64 va, mem_size;      // 段地址（页对齐）与内存大小
    uint32 off, file_size;    // 段内容在文件中的位置（已确认在文件内）
    uint32 flags, _pad;       // p_flags，由 C 换算成页表权限
} elf_seg_t;

typedef struct elf_image {
    uint64 entry;             // 入口（已确认落在可执行段内）
    uint32 nseg, _pad;
    elf_seg_t seg[ELF_MAX_SEGS];   // ELF_MAX_SEGS = 8
} elf_image_t;

int rs_elf_parse(const uint8 *buf, uint64 buf_len, uint64 file_size,
                 uint64 va_min, uint64 va_max, elf_image_t *out);  // 0 或负数错误码
const char *rs_elf_strerror(int code);
```

用户段的地址范围由 C 传入：`va_min = USER_BASE`；`va_max` 取 `MMAP_BEGIN` 与 `USER_BASE + 0xFFFFF000` 中较小的一个，后者是因为 `uvm_heap_grow` 的长度参数是 `uint32`。

## 6.4 校验项

| 检查 | 错误信息 | 基础版本 |
| --- | --- | --- |
| 长度至少 64 字节 | `file too short for an ELF header` | 有 |
| 魔数 `\x7fELF` | `bad magic number` | 有 |
| 64 位、小端、版本 1 | `not a 64-bit ELF` / `not little-endian` / `bad ELF version` | 无 |
| `e_type == ET_EXEC` | `not an executable (e_type != ET_EXEC)` | 无 |
| `e_machine == EM_RISCV` | `not a RISC-V binary` | 无 |
| 程序头大小为 56 | `bad program header entry size` | 有 |
| 程序头数量 1 ~ 64 | `bad number of program headers` | 无 |
| 程序头表在文件内（64 位运算，溢出即拒绝） | `program header table outside the file` | 部分（偏移被截断为 32 位） |
| 程序头表在读入的前 4KB 内 | `program header table not in the first page` | — |
| `filesz <= memsz` | `segment file size larger than memory size` | 有 |
| 段内容在文件内 | `segment data outside the file` | 无（读不够时 panic） |
| 段地址页对齐 | `segment address not page aligned` | 有 |
| 段在用户地址范围内、`va + memsz` 不溢出 | `segment address out of user range` | 部分 |
| 段按地址递增、不重叠 | `segments overlap or are not sorted` | 有 |
| LOAD 段不超过 8 个、至少 1 个 | `too many loadable segments` / `no loadable segment` | 无 |
| 入口在可执行段内 | `entry point not in an executable segment` | 无 |

## 6.5 Rust 的写法如何避免这类错误

- **读取字段**：所有字段都通过 `buf.get(off..off + N)` 读取，越界得到 `None`，再转换成错误码，不可能读到缓冲区外面。
- **算术**：偏移和长度的加法都用 `checked_add`，溢出就拒绝；64 位转 32 位用 `u32::try_from`，超出范围就拒绝，不会被悄悄截断。
- **错误处理**：每一项检查失败都用 `?` 提前返回带原因的错误，`exec` 把原因打印出来（`exec <路径>: rejected: <原因>`），便于定位。
- **`unsafe`**：整个模块只有两处，都在 C 接口函数里：把 C 传来的指针变成切片，以及把结果写回 C 的结构体。每处都注明了 C 一侧要保证什么。解析逻辑本身没有 `unsafe`。

## 6.6 代码位置

| 文件 | 内容 |
| --- | --- |
| `src/kernel/rust/src/elf.rs` | 校验与解析、错误码、C 接口、宿主机单元测试 |
| `src/kernel/rust/mod.h` | `elf_seg_t` / `elf_image_t` 与函数声明 |
| `src/kernel/proc/exec.c` | `parse_elf`（读入文件开头并调用 Rust）、`prepare_heap_rs`（按段表载入）；`load_segment` 读不够时返回错误而不是 panic；C 解析器不再截断偏移；`seg_perm` 由两条路径共用；`#ifdef ASTRA_RUST` 选择实现 |
| `src/kernel/rust/src/lib.rs` | 测试时启用 std，不编译依赖 C 的部分 |
| `src/user/test/test_10.c` | 畸形 ELF 测试 |

## 6.7 测试

**宿主机单元测试**：`elf.rs` 是纯函数，可以在 x86-64 上直接测试：

```bash
cd src/kernel/rust && cargo test --target x86_64-unknown-linux-gnu
```

构造了一个与 Astra 用户程序布局相同的最小 ELF，分 4 组测试：合法文件、ELF 头错误、截断与溢出、段布局错误。实测结果为 `test result: ok. 4 passed; 0 failed`。

**`test_10`**：以 `/bin/echo` 为样本，每个用例改坏一个字段（或截断文件）后写成 `/t10.elf`，再 fork 一个子进程去 exec 它。exec 失败时子进程以 100 退出（判定为「被拒绝」）；exec 成功时 echo 会运行，或者程序跑起来后触发异常被杀死（退出码 -1）。除用例 0 外都应该被拒绝。`test_10 <编号>` 只运行一个用例。

`RUST=1` 下运行 `make run PROG=test_10`，18 个用例全部通过（`all 18 cases passed, kernel still alive`），每个被拒绝的用例都打印了原因。作为对照，在 `RUST=0` 下从 shell 逐个运行 `/test/test_10 <编号>`，分别测了两个版本的 C 解析器：基础版本的（提交 `fb79028`，即本节 C 侧修复之前）和修复后的。实测结果如下：

| 用例 | Rust（RUST=1） | 基础版本的 C（修复前） | 修复后的 C（RUST=0） |
| --- | --- | --- | --- |
| 0 原样复制 `/bin/echo` | 正常运行 | 正常运行 | 正常运行 |
| 1 魔数错误 | 拒绝：`bad magic number` | 拒绝 | 拒绝 |
| 2 32 位 class | 拒绝：`not a 64-bit ELF` | **接受**，程序运行 | **接受**，程序运行 |
| 3 大端 | 拒绝：`not little-endian` | **接受**，程序运行 | **接受**，程序运行 |
| 4 `ET_DYN` | 拒绝：`not an executable` | **接受**，程序运行 | **接受**，程序运行 |
| 5 机器类型 x86-64 | 拒绝：`not a RISC-V binary` | **接受**，程序运行 | **接受**，程序运行 |
| 6 没有程序头 | 拒绝：`bad number of program headers` | **接受**，运行即 `Instruction page fault` 被杀死 | **接受**，运行即 `Instruction page fault` 被杀死 |
| 7 程序头大小错误 | 拒绝：`bad program header entry size` | 拒绝 | 拒绝 |
| 8 程序头表在文件外 | 拒绝：`program header table outside the file` | 拒绝 | 拒绝 |
| 9 程序头偏移 ≥ 4GB | 拒绝：`program header table outside the file` | 拒绝（碰巧，见下） | 拒绝 |
| 10 文件在段中间被截断 | 拒绝：`segment data outside the file` | **内核 panic**：`panic! load_segment: read fail!` | 拒绝 |
| 11 段偏移 ≥ 4GB | 拒绝：`segment data outside the file` | **接受**，偏移被截断成原值，程序照常运行 | 拒绝 |
| 12 `filesz > memsz` | 拒绝 | 拒绝 | 拒绝 |
| 13 `va + memsz` 溢出 | 拒绝：`segment address out of user range` | 拒绝 | 拒绝 |
| 14 段地址不对齐 | 拒绝：`segment address not page aligned` | 拒绝 | 拒绝 |
| 15 两个段重叠 | 拒绝：`segments overlap or are not sorted` | 拒绝 | 拒绝 |
| 16 入口在不可执行段 | 拒绝：`entry point not in an executable segment` | **接受**，运行即 `Instruction page fault` 被杀死 | **接受**，运行即 `Instruction page fault` 被杀死 |
| 17 段在内核高地址 | 拒绝：`segment address out of user range` | 拒绝 | 拒绝 |

- **基础版本的 C** 有 7 个用例处理不当，其中用例 10 让整个内核停机。用例 9 虽然也被拒绝，但从代码看并不是因为检查到了偏移非法：偏移被截断成 `0x40` 后，循环先按真实的程序头载入了各个段，然后继续把后面的字节（代码、数据）当作程序头读取，直到碰上不合法的「程序头」或读出文件末尾才失败。被拒绝只是碰巧。
- **修复后的 C** 处理好了 9、10、11 这三个与偏移、长度、截断有关的用例，任何用例都不会再让内核停机。剩下的 2～6 和 16 属于格式层面的校验：这些文件要么能运行，要么运行后只是进程自己被杀死，不影响内核。C 版有意没有补这些检查。
- **Rust** 18 个用例全部正确拒绝。

**完整回归**：两种构建各跑一轮（每项先 `make clean`）：

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9 | 全部 `test sucess`，无 FAIL | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess`，18 个用例全部通过 | 用例 2～6、16 共 6 个 FAIL（`6 of 18 cases failed`，`test fail`），与上表一致；内核没有 panic，跑完全部用例 |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |


## 6.8 限制

- 程序头表必须位于文件的前 4KB 内（`ld` 生成的程序头表紧跟在 ELF 头之后，Astra 的所有程序都满足）。
- 每次 exec 都多申请、释放一个内核页作为读入缓冲区。
- `RUST=0` 时的 C 解析器只修了安全问题，不做格式层面的校验（上表用例 2～6、16）。
- 段的权限换算、页面映射和文件读取仍在 C 中，Rust 只保证传给它们的数字是合法的。

---

> [← 上一章](05-rust-build.md) · [文档索引](../README.md) · [下一章 →](07-signal.md)
