/*
 * 来源: 本项目原创，拓展八（C 编译器 gcc）。GPL v2。
 * 参考: 整体结构参考 Rui Ueyama 的 chibicc（MIT License）的设计思路，没有复制其代码；指令编码依据 RISC-V 指令集手册与 psABI。
 */
/*
 * elf.c: 把汇编结果写成可执行ELF (ET_EXEC, RISC-V, 64位小端)
 *
 * 文件布局:
 *   0x0000  ELF头 + 程序头表
 *   0x1000  代码段 (只读数据也在这里)        → 装载到0x1000, 权限 R+X
 *   下一页  数据段                           → 装载到代码段之后的下一页, 权限 R+W, bss紧跟其后(不占文件空间)
 *   之后    节头表、符号表、字符串表          → 内核不读, 给objdump/gdb看 (objdump -d 能显示函数名)
 *
 * 段的地址、偏移都按页对齐, 能通过内核的ELF校验 (第6章的Rust解析器)
 */
#include "gcc.h"


static void put16(Buf *b, uint16_t v) { buf_write(b, &v, 2); }
static void put32(Buf *b, uint32_t v) { buf_write(b, &v, 4); }
static void put64(Buf *b, uint64_t v) { buf_write(b, &v, 8); }

static void phdr(Buf *b, uint32_t flags, uint64_t off, uint64_t addr, uint64_t filesz, uint64_t memsz)
{
	put32(b, 1);          // PT_LOAD
	put32(b, flags);
	put64(b, off);
	put64(b, addr);       // p_vaddr
	put64(b, addr);       // p_paddr
	put64(b, filesz);
	put64(b, memsz);
	put64(b, 0x1000);     // p_align
}

static void shdr(Buf *b, uint32_t name, uint32_t type, uint64_t flags, uint64_t addr, uint64_t off,
		 uint64_t size, uint32_t link, uint32_t info, uint64_t align, uint64_t entsize)
{
	put32(b, name);
	put32(b, type);
	put64(b, flags);
	put64(b, addr);
	put64(b, off);
	put64(b, size);
	put32(b, link);
	put32(b, info);
	put64(b, align);
	put64(b, entsize);
}

Buf elf_write(AsmImage *img)
{
	Buf b = {0};
	uint64_t data_memsz = img->bss_addr + img->bss_size - img->data_addr;
	bool has_data = data_memsz > 0;
	int phnum = has_data ? 2 : 1;
	uint64_t text_off = 0x1000;
	uint64_t data_off = text_off + ((img->text.len + 4095) & ~(uint64_t)4095);

	/* 符号表 (.L开头的局部标签不放进去) */
	char **names;
	uint64_t *addrs;
	int *secs;
	int nsym = asm_symbols(&names, &addrs, &secs);
	Buf strtab = {0}, symtab = {0};
	buf_putc(&strtab, '\0');
	symtab.len = 0;
	for (int i = 0; i < 24; i++)
		buf_putc(&symtab, 0);   // 0号符号: 空
	for (int i = 0; i < nsym; i++) {
		if (starts_with(names[i], ".L"))
			continue;
		uint32_t name = (uint32_t)strtab.len;
		buf_puts(&strtab, names[i]);
		buf_putc(&strtab, '\0');
		put32(&symtab, name);
		int type = secs[i] == 0 ? 2 : 1;   // 代码里是函数(STT_FUNC), 否则是对象(STT_OBJECT)
		buf_putc(&symtab, (char)(1 << 4 | type));   // STB_GLOBAL
		buf_putc(&symtab, 0);
		put16(&symtab, (uint16_t)(secs[i] == 3 ? 1 : secs[i] + 1));    // 节号: .text(含只读数据)=1 .data=2 .bss=3
		put64(&symtab, addrs[i]);
		put64(&symtab, 0);
	}
	static const char shstr[] = "\0.text\0.data\0.bss\0.symtab\0.strtab\0.shstrtab";
	enum { N_TEXT = 1, N_DATA = 7, N_BSS = 13, N_SYMTAB = 18, N_STRTAB = 26, N_SHSTRTAB = 34 };

	/* ---- ELF头 ---- */
	static const unsigned char ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0};
	buf_write(&b, ident, 16);
	put16(&b, 2);                 // e_type = ET_EXEC
	put16(&b, 243);               // e_machine = EM_RISCV
	put32(&b, 1);                 // e_version
	put64(&b, img->entry);
	put64(&b, 64);                // e_phoff
	uint64_t shoff_pos = b.len;
	put64(&b, 0);                 // e_shoff, 最后回填
	put32(&b, 4);                 // e_flags: EF_RISCV_FLOAT_ABI_DOUBLE (浮点参数用fa寄存器传递), 没有压缩指令
	put16(&b, 64);                // e_ehsize
	put16(&b, 56);                // e_phentsize
	put16(&b, (uint16_t)phnum);
	put16(&b, 64);                // e_shentsize
	put16(&b, 7);                 // e_shnum
	put16(&b, 6);                 // e_shstrndx

	/* ---- 程序头表 ---- */
	phdr(&b, 5, text_off, img->text_addr, img->text.len, img->text.len);   // R+X
	if (has_data)
		phdr(&b, 6, data_off, img->data_addr, img->data.len, data_memsz); // R+W

	/* ---- 段内容 ---- */
	while (b.len < text_off)
		buf_putc(&b, 0);
	buf_write(&b, img->text.data, img->text.len);
	while (b.len < data_off)
		buf_putc(&b, 0);
	buf_write(&b, img->data.data, img->data.len);

	/* ---- 符号表与字符串表 ---- */
	buf_align(&b, 8, 0);
	uint64_t symtab_off = b.len;
	buf_write(&b, symtab.data, symtab.len);
	uint64_t strtab_off = b.len;
	buf_write(&b, strtab.data, strtab.len);
	uint64_t shstr_off = b.len;
	buf_write(&b, shstr, sizeof(shstr));
	buf_align(&b, 8, 0);

	/* ---- 节头表 ---- */
	uint64_t shoff = b.len;
	shdr(&b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	shdr(&b, N_TEXT, 1, 6, img->text_addr, text_off, img->text.len, 0, 0, 4, 0);       // PROGBITS, AX
	shdr(&b, N_DATA, 1, 3, img->data_addr, data_off, img->data.len, 0, 0, 16, 0);      // PROGBITS, WA
	shdr(&b, N_BSS, 8, 3, img->bss_addr, data_off + img->data.len, img->bss_size, 0, 0, 16, 0); // NOBITS
	shdr(&b, N_SYMTAB, 2, 0, 0, symtab_off, symtab.len, 5, 1, 8, 24);
	shdr(&b, N_STRTAB, 3, 0, 0, strtab_off, strtab.len, 0, 0, 1, 0);
	shdr(&b, N_SHSTRTAB, 3, 0, 0, shstr_off, sizeof(shstr), 0, 0, 1, 0);
	mcopy(b.data + shoff_pos, &shoff, 8);
	return b;
}
