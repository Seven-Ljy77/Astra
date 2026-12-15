> [← 上一章](07-signal.md) · [文档索引](../README.md) · [下一章 →](09-fs-log.md)

# 8 C 编译器 gcc：在 Astra 里编写、编译、运行 C 程序

## 8.1 目标

拓展二之后，Astra 已经有 shell 和 vim。但用户若想写一个新程序，只能回到宿主机交叉编译，再重新生成磁盘映像。
本拓展在 Astra 里提供一个自己编写的 C 编译器 `/bin/gcc`，这样完整的开发流程就能在 Astra 内部闭环：

```
/ $ vim hello.c
/ $ gcc hello.c -o hello
/ $ ./hello
hello, world!
```

设计上的几个决定：

- **一个可执行文件完成全部工作**。没有独立的 `cpp`、`cc1`、`as`、`ld`：`/bin/gcc` 依次做预处理、词法分析、语法分析、代码生成、汇编和 ELF 输出。它是一个普通的 Astra 用户程序。
- **整程序编译，没有链接器**。一次命令行给出组成程序的全部 `.c` / `.s` 文件，再加上 `/lib/crt0.s` 和 `/lib/libc.c`，所有汇编文本交给同一个汇编器，共用一张符号表。不支持 `-c`（分别编译后再链接）。
- **头文件和 C 库以源码形式放在磁盘上**：`/include/*.h`、`/lib/libc.c`、`/lib/crt0.s`。每次编译程序时都把 libc 一起编译。用户可以直接用 vim 阅读和修改它们。
- **语言范围**：C99 的整数子集。`char` 8 位（无符号，与 RISC-V 的约定一致），`short` 16 位，`int` 32 位，`long`、`long long` 和指针 64 位。支持结构体、联合、枚举、typedef、函数指针、可变参数、完整的预处理器等；不支持浮点（见 8.10）。
- **不移植 tcc 等现成编译器**，全部自行编写（参考资料见[第 14 章](14-references.md)）。

## 8.2 整体结构

```
 x.c ─┐                                         (每个 .c 文件一个编译单元)
      ├─ cpp.c 预处理 ─ lex.c 词法 ─ parse.c/type.c 语法与类型 ─ codegen.c 代码生成 ─┐
libc.c┘                                                                              │ 汇编文本(按函数/变量分块)
                                                                                     ▼
crt0.s、用户的 .s ───────────────────────────► main.c 可达性分析(去掉没用到的块) ─► asm.c 两遍汇编 ─► elf.c ─► a.out
```

下表的行数是本章完成时统计的。

| 文件 | 行数 | 内容 |
| --- | --- | --- |
| `src/user/gcc/main.c` | 328 | 驱动程序：命令行选项、调度各阶段、可达性分析、写出文件 |
| `src/user/gcc/lex.c` | 515 | 词法分析：token、字符串/字符常量与转义、整数常量的类型、错误信息（带源码行和 `^` 指示） |
| `src/user/gcc/cpp.c` | 941 | 预处理器：`#include`、对象宏/函数宏、`#` 与 `##`、可变参数宏、`#if` 表达式、条件编译、`__FILE__`/`__LINE__` |
| `src/user/gcc/parse.c` | 2595 | 递归下降语法分析，生成 AST；作用域、声明、初始化器、常量表达式求值 |
| `src/user/gcc/type.c` | 304 | 类型系统：整数提升、通常算术转换、给 AST 节点标注类型 |
| `src/user/gcc/codegen.c` | 960 | 由 AST 生成 RISC-V 汇编文本 |
| `src/user/gcc/asm.c` | 1479 | 两遍汇编器：RV64IM + Zicsr、伪指令、数据伪指令、数字局部标签 |
| `src/user/gcc/elf.c` | 138 | 写出 ELF 可执行文件（程序头、节头、符号表） |
| `src/user/gcc/util.c` `sys.c` `gcc.h` | 474 + 170 + 410 | 内存分配（arena）、字符串、Buf/Vec/HashMap；Astra 与宿主机两套系统接口 |
| `src/user/sysroot/lib/libc.c` | 1628 | C 标准库 |
| `src/user/sysroot/lib/crt0.s` | 31 | 程序入口 `_start`、`__syscall`、信号返回跳板 `__sigreturn` |
| `src/user/sysroot/include/` | 18 个文件，453 行 | `stdio.h` `stdlib.h` `string.h` `ctype.h` `stdarg.h` `stddef.h` `stdint.h` `stdbool.h` `limits.h` `assert.h` `errno.h` `unistd.h` `fcntl.h` `signal.h` `time.h` `sys/stat.h` `sys/wait.h` `astra.h` |

编译器本身只依赖很少的系统接口（读文件、写文件、`brk`、退出、时钟），集中在 `sys.c` 里。
同一份源码也能在宿主机上编译（`make gcc-host`，定义 `GCC_HOST`），开发时用它快速试验。两边编译同一个程序，得到的文件大小相同（例如 hello 都是 22032 字节）。

## 8.3 前端：预处理、词法与语法分析

- **词法**（`lex.c`）：先把文件切成"预处理 token"，预处理结束后才把数字转换成整数常量，并按 C 标准确定类型（`2147483648` 是 `long`，`0x80000000` 是 `unsigned int`）。
  没有结尾引号的 `'` 或 `"` 先作为单独的符号保留，只有在预处理之后仍然存在才报错。这样 `#if 0` 里写 `don't` 不会出错（与 GCC 一致）。
- **预处理**（`cpp.c`）：宏展开使用 Prosser 算法的 hideset（每个 token 记录"已经由哪些宏展开过"），以此保证 `#define SELF SELF + 1` 这样的自引用宏不会无限展开。
  `#if` 有自己的常量表达式求值器（支持 `defined`）。`#include <sys/stat.h>` 这样带目录的名字，在磁盘上对应 `/include/sys_stat.h`（编写这一章时 `mkfs` 只支持一级子目录）。
  `gcc -E` 输出预处理结果：宏展开得到的 token 按宏调用所在的源码行归行。
- **语法与类型**（`parse.c`、`type.c`）：手写的递归下降分析器，生成带类型的 AST。
  `type.c` 负责整数提升和通常算术转换，例如 `unsigned char + unsigned char` 是 `int`，`-1 < 0u` 为假，`-1L < 0u` 为真。
  初始化器支持嵌套大括号、省略大括号、指定初始化器（`[3] = 7`、`.y = 2`）、字符串初始化字符数组、长度未知的数组（`int a[] = {...}`）以及柔性数组成员。
  全局变量的初始值在编译时求值，写成字节和重定位（`&arr[2]`、`"str"`、函数地址都是"某个符号 + 偏移"）；同一个对象内两个地址之差（`&a[5] - &a[0]`）也是常量。
- **错误信息**：给出 `文件:行:列`、源码行和 `^` 指示，例如：

```
/test/gcctest/err_syntax.c:5:2: error: expected ',' or ';' before 'return'
     5 | 	return a;
       | 	^
```

  调用没有声明的函数是错误而不是警告（`implicit declaration of function 'printf' (missing #include?)`），因为按 C89 的隐式声明猜测参数类型，在 64 位下很容易得到错误的结果。

## 8.4 代码生成

`codegen.c` 采用**栈式代码生成**：表达式的结果总是放在 `a0`；二元运算先算一边并压栈，再算另一边，最后弹出到 `t1` 运算。
这种方法不做寄存器分配，生成的代码比优化编译器慢，但正确性容易保证，生成的汇编也容易对照源码阅读。`gcc -S` 的输出里每条语句前都有源码行的注释。

**值的表示**：寄存器里的值总是 64 位的"规范形式"：有符号类型符号扩展，无符号类型零扩展。
运算一律用 64 位指令完成，结果是 32 位类型时再规范化一次：`int` 用 `sext.w`，`unsigned int` 用左移 32 位再逻辑右移 32 位。
这样类型转换大多不需要指令：扩展到更宽的类型时值不变，只有截断到更窄的类型或改变符号时才需要规范化。

**栈帧**（`s0` 是帧指针，等于进入函数时的 `sp`）：

```
        s0 + 8*(i-8)   第 i 个参数 (i >= 8, 由调用者放在栈上)
  s0 ─► ──────────────
        s0-8 .. s0-64  可变参数函数: 序言把 a0~a7 存在这里, 正好与栈上的参数连成一片
        ra, 旧的 s0
        局部变量 ...
  sp ─►
```

- **调用约定**：前 8 个参数放在 `a0~a7`，其余参数按 RISC-V psABI 放在栈上；调用时保证 `sp` 16 字节对齐（代码生成器记录当前压栈的深度，必要时补 8 字节）。
- **可变参数**：`va_list` 就是指向"下一个参数"的 `char *`。`va_start` 由内建的 `__builtin_va_start()` 计算地址，`va_arg(ap, T)` 每次取 8 字节。因为寄存器参数被保存在栈参数的正下方，`printf` 的第 9 个以后的参数也能正确取到。
- **结构体**：赋值是逐字节复制。按值传递时，调用者先把实参复制到自己栈上的临时变量里，传递它的地址，被调用的函数在开头把它复制到同名的局部变量。
  返回结构体时，调用者准备接收返回值的临时变量，把它的地址作为隐藏的第 0 个参数传递。
  因为整个程序（包括 libc）都由同一个编译器编译，这里不必遵守 psABI 对结构体的规定，选用了最简单的方式。
- **分支**：条件分支指令只能跳 ±4KB，而一个长的函数体可能超过这个范围。因此条件跳转一律写成"条件分支越过一条无条件跳转"（`bnez a0, 1f; j .L.else.3; 1:`），无条件跳转 `j` 的范围是 ±1MB。
- **窥孔优化**：局部和全局的标量变量直接用 `lw a0, -20(s0)` 读写，不再先算地址；右操作数是 12 位以内的常数时使用立即数指令（`addi`、`andi`、`slli`、`slti`……）；右操作数是常数或标量变量时直接放进 `t1`，不经过栈。这一步使生成的程序再缩小约 15%（hello 从 26128 字节降到 22032 字节）。

## 8.5 汇编器与 ELF 输出

`asm.c` 是两遍汇编器：第一遍确定每个标签的地址，第二遍生成机器码。

- 指令：RV64I 与 M 扩展的全部指令、Zicsr 的 CSR 指令，以及常用伪指令（`li` `la` `call` `tail` `mv` `not` `neg` `seqz` `bgt` `ble` `j` `ret` 等）。
  `li` 按 64 位常数的值选择最短的指令序列（`lui`/`addi(w)`/`slli` 的递归分解，与 GNU as 的选择相同）。
- 伪指令：`.text` `.data` `.bss` `.rodata` `.section` `.globl` `.align` `.byte` `.half` `.word` `.dword` `.zero` `.string` `.equ` 等；`.file`/`.loc` 用来把错误信息对应回 C 源码行（例如 `err_link.c:6: error: undefined reference to 'helper'`）。
- 数字局部标签（`1:`、`1b`、`1f`），表达式支持 `%hi` / `%lo`。
- 布局：代码段从 `0x1000` 开始（可读可执行），只读数据紧接在代码之后；数据段从下一页开始（可读可写），bss 紧跟其后。
  最初把只读数据和代码混放在同一个节里，后面的指令就可能不再 4 字节对齐，第一个 hello 就因此在 Astra 上触发非法指令异常。现在只读数据单独收集，最后放在代码之后。
- `elf.c` 写出 ELF 头、程序头、节头和符号表（`riscv64-linux-gnu-objdump -d` 能显示函数名），可以通过拓展六中 Rust ELF 校验器的全部检查。

**与 GNU as 交叉验证**：`make gcc-asmcheck` 在宿主机上随机生成 400 条覆盖全部指令、伪指令、`li` 边界常数和数据伪指令的汇编程序，分别用 GNU as + ld 和 Astra gcc 汇编，然后逐字节比较代码段。实测：

```
asmcheck: identical (1908 bytes of .text, 477 source lines)
```

此外，全部测试程序和 libc 经 `gcc -S` 生成的汇编，也都能被 `riscv64-linux-gnu-as` 正常汇编。

## 8.6 去掉没有用到的代码

每次编译都要带上整个 libc（约 1600 行），如果全部放进可执行文件，即使是 hello 也有 91552 字节。
代码生成器因此把每个函数、每个全局变量都生成为一个独立的"块"，并记录它引用了哪些符号（调用、取地址、初始值里的重定位）。
驱动程序从 `main`、`_start` 和汇编文件里出现的符号出发做可达性分析，只把访问到的块交给汇编器，效果相当于链接器的 `--gc-sections`。
`gcc -v` 会报告保留了多少块，例如编译 hello 时是 `kept 35 of 317 functions and variables`。hello 因此从 91552 字节降到 26128 字节。

## 8.7 C 库

`/lib/libc.c` 只用编译器支持的 C 子集写成，宿主机上真正的 GCC 也能编译它（8.9 的对比测试依赖这一点）。

| 部分 | 内容 |
| --- | --- |
| 启动与退出 | `crt0.s` 的 `_start` 调用 `__libc_start_main(argc, argv)`，后者调用 `main` 再调用 `exit`；`exit` 依次运行 `atexit` 注册的函数、刷新所有输出缓冲 |
| 系统调用包装 | `read/write/open/close/lseek/dup/dup2/pipe/fork/execv/execvp/wait/waitpid/getpid/sleep/unlink/link/rename/mkdir/chdir/getcwd/stat/fstat/kill/signal/raise`：参数顺序按 POSIX，在内部转换成 Astra 的约定（例如 Astra 的 `read` 是 `(fd, len, addr)`）；`open` 的 `O_TRUNC`、`O_APPEND` 转换成内核的 `OPEN_TRUNC`、`OPEN_APPEND`（内核支持之前用"先删除再创建"和"打开后移到末尾"代替）；`fork` 和 `execv` 之前先刷新输出缓冲，避免同一段输出被父子进程各输出一次 |
| 内存 | `malloc/free/calloc/realloc`：K&R《C 程序设计语言》8.7 节的空闲链表算法（首次适配、按地址排序、释放时合并相邻块），用 `brk` 扩展堆 |
| 输入输出 | 带缓冲的 `FILE`（标准输出行缓冲、标准错误不缓冲、文件全缓冲）；`fopen` 的 `r/w/a` 与 `+` 模式、`fgets/fputs/fread/fwrite/fseek/ftell/ungetc`；`printf` 系列支持 `-+ #0` 标志、宽度、精度、`*`、`hh/h/l/ll/z` 和 `d i u x X o c s p %`；`scanf` 系列支持 `d i u x o c s n` 和 `*` |
| 其他 | `string.h`、`ctype.h`、`strtol/strtoul/atoi`、`qsort`（快速排序，小区间插入排序）、`bsearch`、`rand/srand`（C 标准中的示例实现）、`assert`、`errno` 与 `strerror/perror` |

`astra.h` 提供 Astra 特有的接口：`uptime()`、`sleep_ticks()`、`consmode()`、`getdents()`，以及直接发起系统调用的 `__syscall(编号, ...)`。

## 8.8 磁盘布局与 mkfs 的改动

```
/
├── bin/     sh ls cat vim ... gcc
├── test/    test_1 ~ test_23
│   ├── gcctest/  编译器测试用例 (c_*.c、err_*.c、multi_*.c、asm_*.s、check.h)
│   └── pytest/   Python 解释器的测试程序与预期输出 (第 16 章)
├── include/ stdio.h stdlib.h ... sys_stat.h sys_wait.h astra.h
├── lib/     crt0.s libc.c
│   └── python/   用 Python 写的标准库模块 (第 16 章)
├── home/    用户的工作区, shell 从这里启动
│   └── demo/     示例程序 (*.c、*.py) 以及 C 程序的参照版本 *.ref
└── dev/     stdin stdout stderr zero null gpt0   (内核启动时创建)
```

- `mkfs` 原来只使用 10 个直接映射块，单个文件不能超过 40KB；而 `gcc` 本身（约 100KB）和 `libc.c` 都超过这个限制。在 Astra 上第一次运行 gcc 时，内核拒绝执行它：`exec /bin/gcc: rejected: segment data outside the file`（文件被截断了，拓展六的 ELF 校验拦下了它）。
  现在 `mkfs` 按照与内核 `inode.c` 相同的布局支持一级间接映射，单个文件最大 8MB。
- `mkfs` 原来会去掉文件的扩展名，现在只去掉 `.elf`，所以 `.c`、`.h`、`.s` 文件保留原名；节点数上限从 128 提高到 256。
- `mkfs` 的 `-d` 后来支持多级目录（如 `-d test/gcctest`），编译器与 Python 解释器的测试文件因此都放在 `/test` 下；它们最初是根目录下的 `/cctest` 和 `/pytest`。Python 的标准库也从 `/pylib` 移到 `/lib/python`，与 Linux 把它放在 `/usr/lib/python3.x` 的做法一致。示例程序最初在 `/demo`，后来增加了用户的工作区 `/home`，示例移到 `/home/demo`。

## 8.9 测试

**test_12：汇编器**（前一阶段完成）。汇编 `/test/gcctest/asm_*.s` 并运行，覆盖函数调用、递归、乘除法、各种数据宽度、`.equ`、64 位 `li`；另外验证向只读段写入时进程被内核终止，以及汇编错误时报告行号且不生成输出文件。

**test_13：C 语言**。在 Astra 里用 `/bin/gcc` 编译 `/test/gcctest` 下的自检程序并运行。每个程序用 `CHECK(表达式, 预期值)` 逐项比较，预期值事先在宿主机上用原生 GCC（`-funsigned-char`，同为 LP64）运行同一份源码验证过：

| 程序 | 检查项 | 内容 |
| --- | --- | --- |
| `c_arith.c` | 104 | 运算优先级、各宽度与符号的运算、整数提升、溢出回绕、32 位截断、常量的类型、复合赋值、自增自减 |
| `c_ptr.c` | 46 | 指针算术、指针差、多维数组、数组指针、指针的指针、字符串、小端字节序、空指针 |
| `c_struct.c` | 65 | 成员布局与对齐、`offsetof`、结构体赋值、嵌套、联合、枚举、链表、匿名成员、柔性数组、按值传递与返回、复合字面量 |
| `c_control.c` | 27 | 各种循环、`break/continue`、`switch`（贯穿、`default`、`case` 范围、`char` 和 `long` 的 `case`）、`goto`、短路求值、超过 4KB 的函数体 |
| `c_func.c` | 25 | 递归、超过 8 个参数（含有局部变量的情况）、函数指针表、回调、`qsort`、可变参数（含超过 8 个的）、`static` 局部变量、返回各种宽度、相互递归 |
| `c_pp.c` | 24 | 对象宏/函数宏、`#` `##`、可变参数宏、嵌套展开、自引用宏、条件编译、`#if` 算术、`__LINE__`、字符串拼接 |
| `c_init.c` | 50 | 全局/局部的标量、数组、结构体初始化，指定初始化器，全局指针的重定位，地址差常量，省略大括号，`static` 局部变量 |
| `c_misc.c` | 30 | `const/volatile`、`sizeof` 的各种形式、`stdint.h`/`stdbool.h`、深层表达式、函数指针与整数的转换、转义字符 |
| `c_libc.c` | 82 | `printf` 各种格式、字符串函数、`strtok`、`ctype`、`strtol`、`sscanf`、`malloc/realloc/free`、`rand`、`rename`、`stderr` 一次写出 |
| `multi_a.c` + `multi_b.c` | 6 | 两个源文件组成一个程序：`extern` 变量、跨文件调用、两个文件里同名的 `static` 函数和变量互不影响 |

另外有 5 个编译错误用例（未声明的变量、缺少分号、隐式声明函数、未定义的函数、浮点数），要求错误信息带有正确的文件名、行号（和列号），退出码为 1，并且不生成输出文件。还检查了 `gcc -S` 和 `gcc -E`。
QEMU 中的实测结果：10 个程序全部输出 `PASS`（共 459 项检查），5 个错误用例和 `-S`、`-E` 检查全部通过，最后输出 `all checks passed`。

开发中这些测试发现并修复了以下问题：

- 长度未知的数组被当成长度 0（`struct pt a[] = {{1, 1}, {2, 2}}` 报错）；
- 多余的初始值只跳过了第一个元素；
- 全局初始化中的地址差不被当作常量；
- `#if 0` 里的单引号报错；
- 链接错误报告的是生成的汇编的行号；
- 超过 8 个参数并且有局部变量的函数，第 9 个以后参数的偏移算错（局部变量在链表中排在形参前面）。

**test_14：与真正的 GCC 对比**。`/home/demo` 下的每个示例程序都由 `Makefile` 在宿主机上用 `riscv64-linux-gnu-gcc -O1` 编译一份参照版本 `/home/demo/<名字>.ref`，使用同样的 `libc.c`、`crt0.s` 和头文件。
test_14 在 Astra 里用 `/bin/gcc` 编译同一份源码，用相同的参数和标准输入运行两个版本，要求退出码和全部输出完全相同（`bench` 输出的耗时除外）。QEMU 中的实测结果（大小是本章完成时测得的，C 库之后有改动，数值会略有变化）：

| 示例 | 内容 | Astra gcc 大小 | GCC -O1 大小 | 输出 |
| --- | --- | --- | --- | --- |
| `hello.c` | 输出参数 | 22032 | 17288 | 相同 |
| `sort.c` | 快速排序（libc）、链表归并排序、堆排序，3000 个随机数，统计比较次数 | 39216 | 17288 | 相同 |
| `files.c` | `fopen/fprintf/fgets`、追加写、`fseek/ftell`、统计行/词/字符、`remove` | 39376 | 17288 | 相同 |
| `pipe.c` | 两个子进程用两条管道组成"产生 → 筛选素数"的流水线，`waitpid` 取退出码 | 30672 | 17288 | 相同 |
| `signal.c` | 处理函数、`raise`、子进程忽略 `SIGINT` 后被 `SIGKILL` 终止（退出码 137） | 26568 | 17288 | 相同 |
| `calc.c` | 递归下降的整数计算器，从标准输入读表达式，支持变量和错误提示 | 30976 | 17288 | 相同 |
| `life.c` | 生命游戏 12 代 | 30640 | 17288 | 相同 |
| `wordfreq.c` | 哈希表统计单词频率并排序 | 43712 | 17288 | 相同 |
| `bench.c` | 计算密集型基准（规模 20） | 39304 | 17288 | 相同（耗时除外） |

参照版本的大小都是 17288 字节，因为 GCC 的输出以页对齐，文件大小不随代码多少变化。
`bench` 的总耗时：Astra gcc 编译的版本 20 个时钟滴答（2 秒），GCC -O1 的版本 2 个滴答。其中 Astra 版本的各项为：斐波那契 1、素数筛 4、矩阵乘法 12、字符串处理 3。
对于计算密集的代码，栈式代码生成大约比 GCC -O1 慢一个数量级，矩阵乘法这类数组下标运算多的代码差距最大。其余示例主要花时间在系统调用上，两个版本的耗时都在 1 个滴答以内（`signal.c` 两者都是 10 个滴答，来自程序里的 `sleep(1)`）。

**编译耗时**：在 QEMU 中运行 `gcc -v /home/demo/hello.c -o hello`，实测输出如下（gcc 的提示信息写到标准错误，sh 会在前面加上 `ERROR:`）：

```
gcc: /home/demo/hello.c: preprocess 3 ms, parse 3 ms, codegen 2 ms
gcc: /lib/libc.c: preprocess 29 ms, parse 38 ms, codegen 28 ms
gcc: kept 35 of 317 functions and variables (the rest are unused)
gcc: assemble 3 file(s): text 15075 bytes, data 96 bytes, bss 1300 bytes (24 ms)
gcc: wrote hello (22032 bytes)
```

一次编译大约 0.1 秒，大部分时间花在每次都要重新编译的 libc 上。编译 `calc.c` 时保留了 344 块中的 66 块，生成的文件为 30976 字节。`/bin/gcc` 本身是 100256 字节。

**完整回归**：两种构建各跑一轮，每一项之前都先 `make clean`。`test_1`、`test_4` 通过管道提供键盘输入。

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9、test_11 ~ test_14 | 全部 `test sucess`，无 FAIL（test_5 ~ test_9、test_11 ~ test_14 都输出 `all checks passed`） | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess` | 6 个 FAIL（[第 6 章](06-rust-elf.md)所述 C 解析器不做的格式检查，预期结果） |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |

## 8.10 限制

- 不支持浮点数（`float`、`double` 以及浮点常量会报错），也没有位域、变长数组、`long double`、内联汇编。
- 整程序编译：不支持 `-c` 和分别编译后的链接，也不能链接宿主机编译的目标文件。
- 结构体的按值传递与返回使用自己的约定，与 psABI 不兼容（Astra 里的程序都由同一个编译器编译，因此不受影响）。
- 不做寄存器分配等优化，计算密集的代码大约比 GCC -O1 慢一个数量级。
- 没有调试信息（`-g` 被忽略）。
- `-O`、`-W`、`-g`、`-std=` 等选项被接受但不起作用，方便直接套用习惯的命令行。

---

> [← 上一章](07-signal.md) · [文档索引](../README.md) · [下一章 →](09-fs-log.md)
