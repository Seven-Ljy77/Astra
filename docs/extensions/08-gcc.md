> [← 上一章](07-signal.md) · [文档索引](../README.md) · [下一章 →](09-fs-log.md)

# 8 C 编译器 gcc：在 Astra 里编写、编译、运行 C 程序

## 8.1 目标

拓展二之后，Astra 已经有 shell 和 vim。但用户若想写一个新程序，只能回到宿主机交叉编译，再重新生成磁盘映像。
本拓展在 Astra 里提供一个自己编写的 C 编译器 `/usr/bin/gcc`，这样完整的开发流程就能在 Astra 内部闭环：

```
/ $ vim hello.c
/ $ gcc hello.c -o hello
/ $ ./hello
hello, world!
```

设计上的几个决定：

- **一个可执行文件完成全部工作**。没有独立的 `cpp`、`cc1`、`as`、`ld`：`/usr/bin/gcc` 依次做预处理、词法分析、语法分析、代码生成、汇编和 ELF 输出。它是一个普通的 Astra 用户程序。
- **整程序编译，没有链接器**。一次命令行给出组成程序的全部 `.c` / `.s` 文件，再加上 `/usr/lib/crt0.s` 和 `/usr/lib/libc.c`，所有汇编文本交给同一个汇编器，共用一张符号表。不支持 `-c`（分别编译后再链接）。
- **头文件和 C 库以源码形式放在磁盘上**：`/usr/include/*.h`、`/usr/lib/libc.c`、`/usr/lib/crt0.s`。每次编译程序时都把 libc 一起编译。用户可以直接用 vim 阅读和修改它们。
- **语言范围**：C99 的大部分。`char` 8 位（无符号，与 RISC-V 的约定一致），`short` 16 位，`int` 32 位，`long`、`long long` 和指针 64 位。`float` 和 `double` 是 IEEE 754 单精度和双精度（后来增加，见 8.10）。支持结构体、联合、枚举、typedef、函数指针、可变参数、完整的预处理器等；不支持的见 8.11。
- **不移植 tcc 等现成编译器**，全部自行编写（参考资料见[第 14 章](14-references.md)）。

## 8.2 整体结构

```
 x.c ─┐                                         (每个 .c 文件一个编译单元)
      ├─ cpp.c 预处理 ─ lex.c 词法 ─ parse.c/type.c 语法与类型 ─ codegen.c 代码生成 ─┐
libc.c┘                                                                              │ 汇编文本(按函数/变量分块)
                                                                                     ▼
crt0.s、用户的 .s ───────────────────────────► main.c 可达性分析(去掉没用到的块) ─► asm.c 两遍汇编 ─► elf.c ─► a.out
```

下表的行数是增加浮点数之后统计的。

| 文件 | 行数 | 内容 |
| --- | --- | --- |
| `src/user/gcc/main.c` | 341 | 驱动程序：命令行选项、调度各阶段、可达性分析、写出文件 |
| `src/user/gcc/lex.c` | 543 | 词法分析：token、字符串/字符常量与转义、数字常量的类型、错误信息（带源码行和 `^` 指示） |
| `src/user/gcc/cpp.c` | 944 | 预处理器：`#include`、对象宏/函数宏、`#` 与 `##`、可变参数宏、`#if` 表达式、条件编译、`__FILE__`/`__LINE__` |
| `src/user/gcc/parse.c` | 2700 | 递归下降语法分析，生成 AST；作用域、声明、初始化器、常量表达式求值 |
| `src/user/gcc/type.c` | 346 | 类型系统：整数提升、通常算术转换、给 AST 节点标注类型 |
| `src/user/gcc/codegen.c` | 1268 | 由 AST 生成 RISC-V 汇编文本，按 psABI 传参 |
| `src/user/gcc/float.c` | 242 | 浮点常量转换成二进制表示（大整数，正确舍入） |
| `src/user/gcc/asm.c` | 1653 | 两遍汇编器：RV64IMFD + Zicsr、伪指令、数据伪指令、数字局部标签 |
| `src/user/gcc/elf.c` | 138 | 写出 ELF 可执行文件（程序头、节头、符号表） |
| `src/user/gcc/util.c` `sys.c` `gcc.h` | 474 + 169 + 426 | 内存分配（arena）、字符串、Buf/Vec/HashMap；Astra 与宿主机两套系统接口 |
| `src/user/sysroot/usr/lib/libc.c` | 2213 | C 标准库 |
| `src/user/sysroot/usr/lib/libm.c` | 968 | 数学库，命令行有 `-lm` 时才编译 |
| `src/user/sysroot/usr/lib/crt0.s` | 41 | 程序入口 `_start`、`__syscall`、开方指令 `__fsqrt_d`、信号返回跳板 `__sigreturn` |
| `src/user/sysroot/usr/include/` | 20 个文件，573 行 | `stdio.h` `stdlib.h` `string.h` `ctype.h` `stdarg.h` `stddef.h` `stdint.h` `stdbool.h` `limits.h` `float.h` `math.h` `assert.h` `errno.h` `unistd.h` `fcntl.h` `signal.h` `time.h` `sys/stat.h` `sys/wait.h` `astra.h` |

编译器本身只依赖很少的系统接口（读文件、写文件、`brk`、退出、时钟），集中在 `sys.c` 里。
同一份源码也能在宿主机上编译（`make gcc-host`，定义 `GCC_HOST`），开发时用它快速试验。两边编译同一个程序，得到的文件大小相同（例如 hello 都是 38816 字节）。

## 8.3 前端：预处理、词法与语法分析

- **词法**（`lex.c`）：先把文件切成"预处理 token"，预处理结束后才把数字转换成整数常量，并按 C 标准确定类型（`2147483648` 是 `long`，`0x80000000` 是 `unsigned int`）。
  没有结尾引号的 `'` 或 `"` 先作为单独的符号保留，只有在预处理之后仍然存在才报错。这样 `#if 0` 里写 `don't` 不会出错（与 GCC 一致）。
- **预处理**（`cpp.c`）：宏展开使用 Prosser 算法的 hideset（每个 token 记录"已经由哪些宏展开过"），以此保证 `#define SELF SELF + 1` 这样的自引用宏不会无限展开。
  `#if` 有自己的常量表达式求值器（支持 `defined`）。`#include <sys/stat.h>` 这样带目录的名字，在磁盘上对应 `/usr/include/sys_stat.h`（编写这一章时 `mkfs` 只支持一级子目录）。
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

`codegen.c` 采用**栈式代码生成**：表达式的结果总是放在 `a0`（浮点在 `fa0`）；二元运算先算一边并压栈，再算另一边，最后弹出到 `t1`（浮点 `fa1`）运算。
这种方法不做寄存器分配，生成的代码比优化编译器慢，但正确性容易保证，生成的汇编也容易对照源码阅读。`gcc -S` 的输出里每条语句前都有源码行的注释。

**值的表示**：寄存器里的值总是 64 位的"规范形式"：有符号类型符号扩展，无符号类型零扩展。
运算一律用 64 位指令完成，结果是 32 位类型时再规范化一次：`int` 用 `sext.w`，`unsigned int` 用左移 32 位再逻辑右移 32 位。
这样类型转换大多不需要指令：扩展到更宽的类型时值不变，只有截断到更窄的类型或改变符号时才需要规范化。

**栈帧**（`s0` 是帧指针，等于进入函数时的 `sp`）：

```
        s0 + 8*i       寄存器放不下的参数 (由调用者放在栈上)
  s0 ─► ──────────────
        s0-8 .. s0-64  可变参数函数: 序言把 a0~a7 存在这里, 正好与栈上的参数连成一片
        ra, 旧的 s0
        局部变量 ...
  sp ─►
```

- **调用约定**：遵守 RISC-V psABI（LP64D），所以与 GCC 编译的代码可以互相调用。整数和指针放在 `a0~a7`，浮点数放在 `fa0~fa7`，放不下的放在栈上；32 位整数在寄存器里一律符号扩展（我们自己的表示里 `unsigned int` 是零扩展的，传参和返回前后各转换一次）。调用时保证 `sp` 16 字节对齐（代码生成器记录当前压栈的深度，必要时补 8 字节）。
- **可变参数**：`va_list` 就是指向"下一个参数"的 `char *`。`va_start` 由内建的 `__builtin_va_start()` 计算地址，`va_arg(ap, T)` 按参数的大小每次取 8 或 16 字节。可变参数里的浮点数按规定放在整数寄存器里，所以只需要保存 `a0~a7`。因为寄存器参数被保存在栈参数的正下方，`printf` 的第 9 个以后的参数也能正确取到。
- **结构体**：赋值按对齐要求每次复制 1、2、4 或 8 字节。大于 16 字节的结构体按值传递时，调用者先把实参复制到自己栈上的临时变量里，传递它的地址，被调用的函数在开头把它复制到同名的局部变量；
  返回时，调用者把接收返回值的临时变量的地址作为隐藏的第 0 个参数传递。不超过 16 字节的结构体放在寄存器里：展开后是一两个成员并且其中有浮点数的，每个成员用一个寄存器（`struct {double x, y;}` 用 `fa0`、`fa1`，`struct {float f; int n;}` 用 `fa0`、`a0`）；其他的按内存内容切成 8 字节的小块放进 `a` 寄存器，可能前一半在 `a7`、后一半在栈上。
  最初因为整个程序都由同一个编译器编译，所有结构体都传地址；增加浮点数时改成了 psABI 的规则。
- **分支**：条件分支指令只能跳 ±4KB，而一个长的函数体可能超过这个范围。因此条件跳转一律写成"条件分支越过一条无条件跳转"（`bnez a0, 1f; j .L.else.3; 1:`），无条件跳转 `j` 的范围是 ±1MB。
- **窥孔优化**：局部和全局的标量变量直接用 `lw a0, -20(s0)` 读写，不再先算地址；右操作数是 12 位以内的常数时使用立即数指令（`addi`、`andi`、`slli`、`slti`……）；右操作数是常数或标量变量时直接放进 `t1`，不经过栈。这一步使当时生成的程序再缩小约 15%（hello 从 26128 字节降到 22032 字节）。

## 8.5 汇编器与 ELF 输出

`asm.c` 是两遍汇编器：第一遍确定每个标签的地址，第二遍生成机器码。

- 指令：RV64I 与 M、F、D 扩展的全部指令（浮点指令可以写出舍入方式，如 `fcvt.w.d a0, fa0, rtz`）、Zicsr 的 CSR 指令，以及常用伪指令（`li` `la` `call` `tail` `mv` `not` `neg` `seqz` `bgt` `ble` `j` `ret` 等）。
  `li` 按 64 位常数的值选择最短的指令序列（`lui`/`addi(w)`/`slli` 的递归分解，与 GNU as 的选择相同）。
- 伪指令：`.text` `.data` `.bss` `.rodata` `.section` `.globl` `.align` `.byte` `.half` `.word` `.dword` `.zero` `.string` `.equ` 等；`.file`/`.loc` 用来把错误信息对应回 C 源码行（例如 `err_link.c:6: error: undefined reference to 'helper'`）。
- 数字局部标签（`1:`、`1b`、`1f`），表达式支持 `%hi` / `%lo`。
- 布局：代码段从 `0x1000` 开始（可读可执行），只读数据紧接在代码之后；数据段从下一页开始（可读可写），bss 紧跟其后。
  最初把只读数据和代码混放在同一个节里，后面的指令就可能不再 4 字节对齐，第一个 hello 就因此在 Astra 上触发非法指令异常。现在只读数据单独收集，最后放在代码之后。
- `elf.c` 写出 ELF 头、程序头、节头和符号表（`riscv64-linux-gnu-objdump -d` 能显示函数名），可以通过拓展六中 Rust ELF 校验器的全部检查。

**与 GNU as 交叉验证**：`make gcc-asmcheck` 在宿主机上随机生成 800 条覆盖全部指令、伪指令、`li` 边界常数和数据伪指令的汇编程序，分别用 GNU as + ld 和 Astra gcc 汇编，然后逐字节比较代码段。实测：

```
asmcheck: identical (3540 bytes of .text, 917 source lines)
```

增加浮点指令时另外换了 40 个随机种子，结果都逐字节一致。

此外，全部测试程序和 libc 经 `gcc -S` 生成的汇编，也都能被 `riscv64-linux-gnu-as` 正常汇编。

## 8.6 去掉没有用到的代码

每次编译都要带上整个 libc（本节的数据是本章完成时测的，当时约 1600 行），如果全部放进可执行文件，即使是 hello 也有 91552 字节。
代码生成器因此把每个函数、每个全局变量都生成为一个独立的"块"，并记录它引用了哪些符号（调用、取地址、初始值里的重定位）。
驱动程序从 `main`、`_start` 和汇编文件里出现的符号出发做可达性分析，只把访问到的块交给汇编器，效果相当于链接器的 `--gc-sections`。
`gcc -v` 会报告保留了多少块，例如编译 hello 时是 `kept 35 of 317 functions and variables`。hello 因此从 91552 字节降到 26128 字节。现在 hello 是 `kept 50 of 379`、38816 字节：libc 变大了，`printf` 里增加的浮点输出代码也总会被带上，因为编译时不知道格式字符串里有没有 `%f`。

## 8.7 C 库

`/usr/lib/libc.c` 只用编译器支持的 C 子集写成，宿主机上真正的 GCC 也能编译它（8.9 的对比测试依赖这一点）。

| 部分 | 内容 |
| --- | --- |
| 启动与退出 | `crt0.s` 的 `_start` 调用 `__libc_start_main(argc, argv)`，后者调用 `main` 再调用 `exit`；`exit` 依次运行 `atexit` 注册的函数、刷新所有输出缓冲 |
| 系统调用包装 | `read/write/open/close/lseek/dup/dup2/pipe/fork/execv/execvp/wait/waitpid/getpid/sleep/unlink/link/rename/mkdir/chdir/getcwd/stat/fstat/kill/signal/raise`：参数顺序按 POSIX，在内部转换成 Astra 的约定（例如 Astra 的 `read` 是 `(fd, len, addr)`）；`open` 的 `O_TRUNC`、`O_APPEND` 转换成内核的 `OPEN_TRUNC`、`OPEN_APPEND`（内核支持之前用"先删除再创建"和"打开后移到末尾"代替）；`fork` 和 `execv` 之前先刷新输出缓冲，避免同一段输出被父子进程各输出一次 |
| 内存 | `malloc/free/calloc/realloc`：K&R《C 程序设计语言》8.7 节的空闲链表算法（首次适配、按地址排序、释放时合并相邻块），用 `brk` 扩展堆 |
| 输入输出 | 带缓冲的 `FILE`（标准输出行缓冲、标准错误不缓冲、文件全缓冲）；`fopen` 的 `r/w/a` 与 `+` 模式、`fgets/fputs/fread/fwrite/fseek/ftell/ungetc`；`printf` 系列支持 `-+ #0` 标志、宽度、精度、`*`、`hh/h/l/ll/z` 和 `d i u x X o c s p % f e g a`；`scanf` 系列支持 `d i u x o c s n f e g a` 和 `*` |
| 浮点 | `strtod/strtof/atof`、`math.h` 的分类宏（`isnan` 等）；数学函数在 `libm.c`，见 8.10 |
| 其他 | `string.h`、`ctype.h`、`strtol/strtoul/atoi`、`qsort`（快速排序，小区间插入排序）、`bsearch`、`rand/srand`（C 标准中的示例实现）、`assert`、`errno` 与 `strerror/perror` |

`astra.h` 提供 Astra 特有的接口：`uptime()`、`sleep_ticks()`、`consmode()`、`getdents()`，以及直接发起系统调用的 `__syscall(编号, ...)`。

## 8.8 磁盘布局与 mkfs 的改动

```
/
├── bin/     基本命令: sh ls cat cp mv rm mkdir touch echo head grep wc clear ps kill sleep df free uname uptime
├── sbin/    系统管理: ifconfig update
├── usr/
│   ├── bin/      应用程序: gcc python vim code ping nslookup wget tftp httpd nc
│   ├── include/  stdio.h stdlib.h ... sys_stat.h sys_wait.h astra.h
│   ├── lib/      crt0.s libc.c libm.c
│   │   └── python/   用 Python 写的标准库模块 (第 16 章)
│   └── share/
│       └── code/     浏览器编辑器的网页 (第 17 章)
├── test/    test_1 ~ test_24, 实验程序 fsbench crash panic
│   ├── gcctest/  编译器测试用例 (c_*.c、err_*.c、multi_*.c、asm_*.s、check.h)
│   ├── pytest/   Python 解释器的测试程序与预期输出 (第 16 章)
│   └── ref/      示例 C 程序的参照版本 *.ref (宿主机 GCC 编译, test_14 使用)
├── home/    用户的工作区, shell 从这里启动
│   └── demo/     示例程序 (*.c、*.py)
└── dev/     stdin stdout stderr zero null gpt0   (内核启动时创建)
```

目录的划分参考 Linux 的目录标准 FHS。现在许多发行版把 `/bin` 合并进 `/usr/bin`，只留一个符号链接；Astra 没有符号链接，所以采用合并之前的分法：离开它系统就不好用的基本命令在 `/bin`，其他应用程序在 `/usr/bin`。没有对应功能的目录（`/etc`、`/proc` 等）不创建。
源码目录与磁盘目录对应：`src/user/{bin,sbin,usr.bin,test}` 分别装到 `/bin`、`/sbin`、`/usr/bin`、`/test`，`src/user/sysroot` 下的文件按原来的目录结构复制。增加一个程序只要把源文件放进相应的目录。

- `mkfs` 原来只使用 10 个直接映射块，单个文件不能超过 40KB；而 `gcc` 本身（当时约 100KB）和 `libc.c` 都超过这个限制。在 Astra 上第一次运行 gcc 时，内核拒绝执行它：`exec /bin/gcc: rejected: segment data outside the file`（文件被截断了，拓展六的 ELF 校验拦下了它）。
  现在 `mkfs` 按照与内核 `inode.c` 相同的布局支持一级间接映射，单个文件最大 8MB。
- `mkfs` 原来会去掉文件的扩展名，现在只去掉 `.elf`，所以 `.c`、`.h`、`.s` 文件保留原名；节点数上限从 128 提高到 256。
- `mkfs` 的 `-d` 后来支持多级目录（如 `-d test/gcctest`），编译器与 Python 解释器的测试文件因此都放在 `/test` 下；它们最初是根目录下的 `/cctest` 和 `/pytest`。Python 的标准库也从 `/pylib` 移到 `/lib/python` 再移到 `/usr/lib/python`，与 Linux 把它放在 `/usr/lib/python3.x` 的做法一致。示例程序最初在 `/demo`，后来增加了用户的工作区 `/home`，示例移到 `/home/demo`。头文件与 C 库最初在 `/include`、`/lib`，全部程序都在 `/bin`；程序增加到 35 个以后才分成现在的目录。

## 8.9 测试

**test_12：汇编器**（前一阶段完成）。汇编 `/test/gcctest/asm_*.s` 并运行，覆盖函数调用、递归、乘除法、各种数据宽度、`.equ`、64 位 `li`；另外验证向只读段写入时进程被内核终止，以及汇编错误时报告行号且不生成输出文件。

**test_13：C 语言**。在 Astra 里用 `/usr/bin/gcc` 编译 `/test/gcctest` 下的自检程序并运行。每个程序用 `CHECK(表达式, 预期值)` 逐项比较，预期值事先在宿主机上用原生 GCC（`-funsigned-char`，同为 LP64）运行同一份源码验证过：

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
| `c_float.c` | 101 | 浮点常量、类型转换、运算的逐位结果、NaN 与比较、作为条件、自增自减、全局初始值、传参与返回、可变参数、用寄存器传递的结构体 |
| `c_floatio.c` | 37 | `printf` 的 `%f %e %g %a` 与各种标志、`strtod`、`strtof`、`scanf` |
| `c_math.c` | 84 | 数学库（用 `-lm` 编译）：各函数的值、特殊值、恒等式 |
| `abi_c.c` + `abi_s.s` | 13 | 与手写的汇编函数互相调用，汇编一侧直接按 psABI 使用寄存器 |
| `multi_a.c` + `multi_b.c` | 6 | 两个源文件组成一个程序：`extern` 变量、跨文件调用、两个文件里同名的 `static` 函数和变量互不影响 |

另外有 7 个编译错误用例（未声明的变量、缺少分号、隐式声明函数、未定义的函数、`long double`、浮点数取余、用了数学函数而没有写 `-lm`），要求错误信息带有正确的文件名、行号（和列号），退出码为 1，并且不生成输出文件。还检查了 `gcc -S` 和 `gcc -E`。
QEMU 中的实测结果：14 个程序全部输出 `PASS`（共 694 项检查），7 个错误用例和 `-S`、`-E` 检查全部通过，最后输出 `all checks passed`。

开发中这些测试发现并修复了以下问题：

- 长度未知的数组被当成长度 0（`struct pt a[] = {{1, 1}, {2, 2}}` 报错）；
- 多余的初始值只跳过了第一个元素；
- 全局初始化中的地址差不被当作常量；
- `#if 0` 里的单引号报错；
- 链接错误报告的是生成的汇编的行号；
- 超过 8 个参数并且有局部变量的函数，第 9 个以后参数的偏移算错（局部变量在链表中排在形参前面）。

**test_14：与真正的 GCC 对比**。`/home/demo` 下的每个示例程序都由 `mk/user.mk` 在宿主机上用 `riscv64-linux-gnu-gcc -O1` 编译一份参照版本 `/test/ref/<名字>.ref`，使用同样的 `libc.c`、`crt0.s` 和头文件。
test_14 在 Astra 里用 `/usr/bin/gcc` 编译同一份源码，用相同的参数和标准输入运行两个版本，要求退出码和全部输出完全相同（`bench` 输出的耗时除外）。QEMU 中的实测结果（大小是增加浮点数之后测得的）：

| 示例 | 内容 | Astra gcc 大小 | GCC -O1 大小 | 输出 |
| --- | --- | --- | --- | --- |
| `hello.c` | 输出参数 | 38816 | 25480 | 相同 |
| `sort.c` | 快速排序（libc）、链表归并排序、堆排序，3000 个随机数，统计比较次数 | 55992 | 25480 | 相同 |
| `files.c` | `fopen/fprintf/fgets`、追加写、`fseek/ftell`、统计行/词/字符、`remove` | 56152 | 25480 | 相同 |
| `pipe.c` | 两个子进程用两条管道组成"产生 → 筛选素数"的流水线，`waitpid` 取退出码 | 47448 | 25480 | 相同 |
| `signal.c` | 处理函数、`raise`、子进程忽略 `SIGINT` 后被 `SIGKILL` 终止（退出码 137） | 43344 | 25480 | 相同 |
| `calc.c` | 递归下降的整数计算器，从标准输入读表达式，支持变量和错误提示 | 47760 | 25480 | 相同 |
| `life.c` | 生命游戏 12 代 | 47416 | 25480 | 相同 |
| `wordfreq.c` | 哈希表统计单词频率并排序 | 60464 | 25480 | 相同 |
| `mandel.c` | 用字符画 Mandelbrot 集（`double` 运算） | 47224 | 25480 | 相同 |
| `orbit.c` | 模拟太阳、地球、木星的运动，输出位置、角度和能量误差（`-lm`） | 77544 | 37912 | 相同 |
| `bench.c` | 计算密集型基准（规模 20） | 56112 | 25480 | 相同（耗时除外） |

不用数学库的参照版本大小都是 25480 字节，因为 GCC 的输出以页对齐，文件大小不随代码多少变化。
`bench` 的总耗时：Astra gcc 编译的版本 19 个时钟滴答（1.9 秒），GCC -O1 的版本 3 个滴答。其中 Astra 版本的各项为：斐波那契 1、素数筛 3、矩阵乘法 11、浮点积分 1、字符串处理 3。
对于计算密集的代码，栈式代码生成大约比 GCC -O1 慢一个数量级，矩阵乘法这类数组下标运算多的代码差距最大。其余示例主要花时间在系统调用上，两个版本的耗时都在 1 个滴答以内（`signal.c` 两者都是 10 个滴答，来自程序里的 `sleep(1)`）。

**编译耗时**：在 QEMU 中运行 `gcc -v /home/demo/hello.c -o hello`，实测输出如下（gcc 的提示信息写到标准错误，sh 会在前面加上 `ERROR:`）：

```
gcc: /home/demo/hello.c: preprocess 5 ms, parse 4 ms, codegen 2 ms
gcc: /lib/libc.c: preprocess 38 ms, parse 62 ms, codegen 56 ms
gcc: kept 50 of 379 functions and variables (the rest are unused)
gcc: assemble 3 file(s): text 31637 bytes, data 96 bytes, bss 1300 bytes (45 ms)
gcc: wrote hello (38816 bytes)
```

一次编译大约 0.2 秒（加上 `-lm` 约 0.3 秒），大部分时间花在每次都要重新编译的 libc 上。`/usr/bin/gcc` 本身是 120960 字节。

**完整回归**（本章完成时的记录，最新的见 [testing.md](../testing.md)）：两种构建各跑一轮，每一项之前都先 `make clean`。`test_1`、`test_4` 通过管道提供键盘输入。

| 项目 | RUST=1 | RUST=0 |
| --- | --- | --- |
| test_1 ~ test_9、test_11 ~ test_14 | 全部 `test sucess`，无 FAIL（test_5 ~ test_9、test_11 ~ test_14 都输出 `all checks passed`） | 全部 `test sucess`，无 FAIL |
| test_10 | `test sucess` | 6 个 FAIL（[第 6 章](06-rust-elf.md)所述 C 解析器不做的格式检查，预期结果） |
| `TEST=1`（lab7） | `hello, world!` | `hello, world!` |
| `TEST=4`（lab8） | `test end` | `test end` |

## 8.10 浮点数

最初的编译器只支持整数。内核后来能在进程切换、信号和 fork 时保存浮点寄存器（[architecture.md 5.1 节](../architecture.md#51-浮点现场)），这一节在它的基础上给编译器和 C 库加上 `float` 与 `double`，内核没有改动。

**常量**。`0.1` 不能用二进制精确表示，C 标准要求取最接近的数。用 `double` 乘以 10 的幂会累积误差，所以 `float.c` 把常量写成两个大整数的商，用长除法求出前 64 位，再根据余数做唯一一次舍入。`0.1f` 直接舍入成 24 位，不经过 `double`，否则会舍入两次，偶尔差一个最低位。

**转换与运算**。`int`、`float`、`double` 混合运算按 C 的规则自动转换；浮点数转换成整数时向 0 取整（`rtz`）。有两处不能沿用整数的做法：

- `d++` 原来改写成 `(d += 1) - 1`。浮点数加 1 再减 1 不一定是原来的值（例如 `1e16`），所以先把旧值存进临时变量。
- `if (d)` 要与 0 比较，不能看二进制表示是否全 0：`-0.0` 是假，NaN 是真。

全局变量的初始值（如 `double a = 1.0 / 3;`）在编译时求值，超出范围的转换和 NaN 的表示都统一成 RISC-V 硬件的结果，因此在宿主机上和在 Astra 里编译得到的文件相同。

**输入输出**。`printf` 把一个 `double` 写成准确的十进制展开（最多 767 位有效数字，用以 10⁹ 为基数的大整数计算），再按要求的位数舍入，所以 `%.21f` 输出的每一位都是对的。`strtod` 与编译器处理常量的方法相同。

**数学库** `/usr/lib/libm.c`。与 Linux 一样，要写 `-lm` 才会编译它；没有写时报告 `undefined reference to 'sin'`。函数分三步计算：用恒等式把参数缩小到很小的范围；缩小后的参数用两个 `double` 之和表示（约 106 位）；级数只用来求比它小得多的修正量。`sin(1e22)` 这样的大参数用 2/π 的前 1280 位做整数乘法来缩小，不会损失精度。

**验证**：

- 编译器的常量：7000 个随机数和边界值（包括恰好在两个浮点数正中间的），与 `riscv64-linux-gnu-gcc` 生成的数据逐位相同。
- 调用约定：随机生成函数（每份 150 个，参数是各种整数、浮点数和 24 种结构体，三分之一带可变参数），调用者和被调用者分别用 Astra gcc 和 GNU gcc 编译，四种组合在 Astra 里的输出都相同。共 16 份。
- 表达式：随机生成带有转换、比较、赋值、自增的浮点表达式（每份 400 条语句），与 GNU gcc 编译的程序逐位比较，共 38 份，全部相同。
- C 库：`make libm-check` 在宿主机上把 `libc.c`、`libm.c` 与 glibc 比较，也在 CI 中运行。`printf` 和 `strtod`、`strtof`、`scanf` 各 30 万次随机比较没有差异；数学函数各 10 万个随机参数，以 glibc 的 `long double` 版本为准，误差都小于 1 ulp（ulp 是结果的最低一位代表的大小，正确舍入时误差不超过 0.5）。部分结果：

| 函数 | 最大误差（ulp） | 没有取到最近值的比例 |
| --- | --- | --- |
| `sin`（-10 ~ 10 / 任意大小） | 0.732 / 0.746 | 1.58% / 0.78% |
| `tan`（-10 ~ 10 / 任意大小） | 0.853 / 0.829 | 2.32% / 1.20% |
| `exp`（-745 ~ 710） | 0.668 | 1.20% |
| `expm1`（-2 ~ 2） | 0.921 | 2.18% |
| `log`（0.5 ~ 2） | 0.761 | 3.15% |
| `atan2`（-5 ~ 5） | 0.507 | 0.03% |
| `pow`（四组范围） | 0.509 | 0.03% |
| `sqrt` `floor` `round` `fmod` `remainder` | 正确舍入或精确 | — |

`libm-check` 写好后第一次运行就发现了一个错误：`sinh` 和 `cosh` 的参数在 692 ~ 700 时得到 NaN，因为双倍精度乘法要先把数乘以 2²⁷，数本身接近 10³⁰¹ 时就溢出了。现在参数大于 40 时直接用 eˣ/2（e⁻ˣ 已经小到没有影响）。

两处有意与 glibc 不同：glibc 2.35 用 `%#g` 输出 999999.5 时写成 `1.e+06`，C 标准要求保留末尾的 0，我们输出 `1.00000e+06`；数学函数不设置 `errno`。

## 8.11 限制

- 不支持 `long double`、`_Complex`（会报错），也没有位域、变长数组、内联汇编。
- 浮点运算不做乘加合并，也没有 `fenv.h`（不能从 C 里改变舍入方式）。
- 对齐要求为 16 字节的结构体按值传递时没有按 psABI 对齐寄存器。
- 整程序编译：不支持 `-c` 和分别编译后的链接，也不能链接宿主机编译的目标文件。
- 不做寄存器分配等优化，计算密集的代码大约比 GCC -O1 慢一个数量级。
- 没有调试信息（`-g` 被忽略）。
- `-O`、`-W`、`-g`、`-std=` 等选项被接受但不起作用，方便直接套用习惯的命令行。

---

> [← 上一章](07-signal.md) · [文档索引](../README.md) · [下一章 →](09-fs-log.md)
