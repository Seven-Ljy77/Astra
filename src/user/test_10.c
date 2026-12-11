/*
 * 来源: 本项目原创，拓展六的测试。GPL v2。
 */
/*
	测试十 (Astra拓展) exec对畸形ELF文件的处理
	以/bin/echo为样本, 每个用例改坏它的一个字段 (或截断文件), 写成/t10.elf后fork一个子进程去exec它:
	  - exec失败: 子进程以100退出 (被拒绝)
	  - exec成功: echo正常运行并以0退出, 或者程序跑起来后触发异常被内核杀死 (退出码-1)
	除了用例0 (原样复制, 应该能运行), 其他用例都应该被exec拒绝, 并且内核不能崩溃。

	用法: test_10          依次运行全部用例
	      test_10 <编号>   只运行一个用例 (用于对比RUST=0时C版解析器的表现: 有的用例会让C版内核panic)
*/
#include "help.h"

#define ELF_PATH "/t10.elf"
#define REJECTED 100

static uint8 orig[16384], work[16384];
static uint32 orig_len;
static int fails = 0;

/* 小端写入 */
static void put16(uint8 *b, uint32 off, uint16 v) { for (int i = 0; i < 2; i++) b[off + i] = (uint8)(v >> (8 * i)); }
static void put64(uint8 *b, uint32 off, uint64 v) { for (int i = 0; i < 8; i++) b[off + i] = (uint8)(v >> (8 * i)); }
static uint16 get16(uint8 *b, uint32 off) { return (uint16)(b[off] | (b[off + 1] << 8)); }
static uint32 get32(uint8 *b, uint32 off) { uint32 v = 0; for (int i = 3; i >= 0; i--) v = (v << 8) | b[off + i]; return v; }
static uint64 get64(uint8 *b, uint32 off) { uint64 v = 0; for (int i = 7; i >= 0; i--) v = (v << 8) | b[off + i]; return v; }

/* ELF头字段的偏移 */
#define E_TYPE 16
#define E_MACHINE 18
#define E_ENTRY 24
#define E_PHOFF 32
#define E_PHENTSIZE 54
#define E_PHNUM 56
/* 程序头字段的偏移 */
#define P_OFFSET 8
#define P_VADDR 16
#define P_FILESZ 32
#define P_MEMSZ 40

/* 第k个LOAD程序头在文件中的偏移 (k从0开始) */
static uint32 load_ph(int k)
{
	uint32 phoff = (uint32)get64(orig, E_PHOFF);
	for (uint32 i = 0; i < get16(orig, E_PHNUM); i++) {
		uint32 h = phoff + i * 56;
		if (get32(orig, h) == 1 && k-- == 0)
			return h;
	}
	return 0;
}

/* 改坏work并返回要写入的文件长度 */
static uint32 mutate(int id)
{
	uint32 code = load_ph(0), data = load_ph(1), len = orig_len;
	switch (id) {
	case 1:  work[1] = 'X'; break;                                              /* 魔数错误 */
	case 2:  work[4] = 1; break;                                                /* 32位ELF */
	case 3:  work[5] = 2; break;                                                /* 大端 */
	case 4:  put16(work, E_TYPE, 3); break;                                     /* 共享库(ET_DYN) */
	case 5:  put16(work, E_MACHINE, 62); break;                                 /* x86-64 */
	case 6:  put16(work, E_PHNUM, 0); break;                                    /* 没有程序头 */
	case 7:  put16(work, E_PHENTSIZE, 32); break;                               /* 程序头大小不对 */
	case 8:  put64(work, E_PHOFF, orig_len + 100); break;                       /* 程序头表在文件外 */
	case 9:  put64(work, E_PHOFF, get64(orig, E_PHOFF) + 0x100000000ul); break;  /* 程序头偏移 >= 4GB */
	case 10: len = get64(orig, code + P_OFFSET) + 0x800; break;                 /* 文件被截断 */
	case 11: put64(work, code + P_OFFSET, get64(orig, code + P_OFFSET) + 0x100000000ul); break; /* 段偏移 >= 4GB */
	case 12: put64(work, data + P_FILESZ, get64(orig, data + P_MEMSZ) + 0x1000); break;        /* filesz > memsz */
	case 13: put64(work, data + P_VADDR, 0xfffffffffffff000ul); break;          /* va + memsz 溢出 */
	case 14: put64(work, data + P_VADDR, get64(orig, data + P_VADDR) + 0x10); break;           /* va 不对齐 */
	case 15: put64(work, data + P_VADDR, get64(orig, code + P_VADDR)); break;   /* 两个段重叠 */
	case 16: put64(work, E_ENTRY, get64(orig, data + P_VADDR)); break;          /* 入口在不可执行的段 */
	case 17: put64(work, data + P_VADDR, 0x3fffffe000ul); break;                /* 段放进内核使用的高地址 */
	default: break;
	}
	return len;
}

static char *names[] = {
	"original /bin/echo",
	"bad magic",
	"32-bit ELF class",
	"big-endian",
	"not ET_EXEC (shared object)",
	"wrong machine (x86-64)",
	"no program headers",
	"wrong program header size",
	"program header table beyond end of file",
	"program header offset >= 4GB",
	"file truncated in the middle of a segment",
	"segment offset >= 4GB",
	"segment filesz > memsz",
	"segment va + memsz overflows",
	"segment va not page aligned",
	"segments overlap",
	"entry point in a non-executable segment",
	"segment in kernel address range",
};
#define N_CASE (int)(sizeof(names) / sizeof(names[0]))

/* 运行一个用例, 返回子进程的退出码 */
static int run_case(int id)
{
	for (uint32 i = 0; i < orig_len; i++)
		work[i] = orig[i];
	uint32 len = mutate(id);

	sys_unlink(ELF_PATH);
	uint32 fd = sys_open(ELF_PATH, OPEN_CREATE | OPEN_WRITE);
	if (fd == (uint32)-1 || sys_write(fd, len, work) != len) {
		fprintf(STDOUT, "cannot write %s\n", ELF_PATH);
		return -2;
	}
	sys_close(fd);

	fprintf(STDOUT, "case %d: %s\n", id, names[id]);
	int pid = sys_fork();
	if (pid == 0) {
		char *argv[] = {"t10.elf", "    (echo is running)", NULL};
		sys_exec(ELF_PATH, argv);
		sys_exit(REJECTED); /* 只有exec失败才会走到这里 */
	}
	uint32 status = 0;
	sys_waitpid(pid, &status, 0);
	sys_unlink(ELF_PATH);
	return (int)status;
}

static void check_case(int id)
{
	int st = run_case(id);
	if (id == 0) {
		fprintf(STDOUT, st == 0 ? "[ ok ] runs normally\n" : "[FAIL] exit status %d\n", st);
		if (st != 0)
			fails++;
		return;
	}
	if (st == REJECTED)
		fprintf(STDOUT, "[ ok ] rejected by exec\n");
	else {
		fprintf(STDOUT, st == 0 ? "[FAIL] accepted, the program ran and exited 0\n"
					: "[FAIL] accepted, the program ran and was killed (status %d)\n", st);
		fails++;
	}
}

void main(int argc, char *argv[])
{
	uint32 fd = sys_open("/bin/echo", OPEN_READ);
	if (fd == (uint32)-1) {
		fprintf(STDOUT, "cannot open /bin/echo\n");
		sys_exit(1);
	}
	orig_len = sys_read(fd, sizeof(orig), orig);
	sys_close(fd);
	if (orig_len == 0 || orig_len == (uint32)-1 || orig_len == sizeof(orig) || load_ph(1) == 0) {
		fprintf(STDOUT, "unexpected /bin/echo layout\n");
		sys_exit(1);
	}

	/* 带一个数字参数: 只运行这个用例 (initcode启动时传的是"111 222 333", 当作运行全部) */
	if (argc >= 2) {
		int id = atoi(argv[1]);
		if (id >= 0 && id < N_CASE && strcmp(argv[1], "111") != 0) {
			check_case(id);
			sys_exit(fails == 0 ? 0 : 1);
		}
	}

	for (int id = 0; id < N_CASE; id++)
		check_case(id);

	if (fails == 0)
		fprintf(STDOUT, "all %d cases passed, kernel still alive\n", N_CASE);
	else
		fprintf(STDOUT, "%d of %d cases failed\n", fails, N_CASE);
	sys_exit(fails == 0 ? 0 : 1);
}
