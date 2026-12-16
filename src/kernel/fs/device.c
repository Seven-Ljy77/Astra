/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab9 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
/*
 * 设备文件: /dev/stdin, /dev/stdout, /dev/stderr, /dev/zero, /dev/null, /dev/gpt0
 * 来源: ECNU-OSLAB-2026 lab9框架 (读写函数由教师给出, device_init等由本项目实现)
 */
#include "mod.h"
#include "../proc/mod.h"
#include "../syscall/type.h"

device_t device_table[N_DEVICE];

/* 标准输入设备 */
static uint32 device_stdin_read(uint32 len, uint64 dst, bool is_user_dst)
{
	return cons_read(len, dst, is_user_dst);
}

/* 标准输出设备 */
static uint32 device_stdout_write(uint32 len, uint64 src, bool is_user_src)
{
	return cons_write(len, src, is_user_src);
}

/* 标准错误输出设备 */
static uint32 device_stderr_write(uint32 len, uint64 src, bool is_user_src)
{
	uint32 gen;
	if (tty_current(&gen) == 0) // 前缀打印在串口上, 只在控制终端是串口时加
		printf("ERROR: ");
	return cons_write(len, src, is_user_src);
}

/* 无限0流 */
static uint32 device_zero_read(uint32 len, uint64 dst, bool is_user_dst)
{
	uint32 write_len = 0, cut_len = 0;

	uint64 src = (uint64)pmem_alloc_reserve(true, 0);
	if (src == 0)
		return 0; /* 内核页耗尽 */
	proc_t *p = myproc();

	while (write_len < len)
	{
		cut_len = MIN(len - write_len, PGSIZE);
		
		if (is_user_dst) {
			if (uvm_copyout(p->mm->pgtbl, dst, src, cut_len) < 0)
				break; // 用户地址非法: 返回已经写入的部分
		} else
			memmove((void*)dst, (void*)src, cut_len);

		dst += cut_len;
		write_len += cut_len;
	}

	pmem_free(src, true);

	return write_len;
}

/* 空设备读取 */
static uint32 device_null_read(uint32 len, uint64 dst, bool is_user_dst)
{
	return 0;
}

/* 空设备写入 */
static uint32 device_null_write(uint32 len, uint64 src, bool is_user_src)
{
	return len;
}

/* 彩蛋: 笨蛋GPT */
static uint32 device_gpt0_write(uint32 len, uint64 src, bool is_user_src)
{
	char tmp[STR_MAXLEN + 1];
	proc_t *p = myproc();
	uint32 cut_len = MIN(len, (uint32)STR_MAXLEN); // 太长的提问只看前面的部分

	if (is_user_src) {
		if (uvm_copyin(p->mm->pgtbl, (uint64)tmp, src, cut_len) < 0)
			return 0;
	} else
		memmove(tmp, (void*)src, cut_len);
	tmp[cut_len] = '\0';

	if (strncmp(tmp, "Hello", sizeof(tmp)) == 0) {
		printf("Hi, I am gpt0!\n");
	} else if (strncmp(tmp, "Guess who I am", sizeof(tmp)) == 0) {
		printf("Your procid is %d and name is %s.\n", p->pid, p->name);
	} else if (strncmp(tmp, "How many free memory left", sizeof(tmp)) == 0) {
		uint32 kernel_free_pages, user_free_pages;
		pmem_stat(&kernel_free_pages, &user_free_pages);
		printf("We have %d free pages in kernel space, %d free pages in user space!\n",
			kernel_free_pages, user_free_pages);
	} else if (strncmp(tmp, "Good job", sizeof(tmp)) == 0) {
		printf("Thanks for your kind words!\n");
	} else {
		printf("Sorry, I can not understand it.\n");
	}

	return len;
}

/* 注册设备 */
static void device_register(uint32 index, char* name,
	uint32(*read)(uint32, uint64, bool),
	uint32(*write)(uint32, uint64, bool))
{
	int i;
	for (i = 0; i < MAXLEN_FILENAME - 1 && name[i] != '\0'; i++)
		device_table[index].name[i] = name[i];
	device_table[index].name[i] = '\0';
	device_table[index].read = read;
	device_table[index].write = write;
}

/*
	初始化device_table, 并保证/dev/xxx在磁盘中存在
	device_table用inode->major作为下标, 所以注册时直接使用INODE_MAJOR_XXX
*/
void device_init()
{
	memset(device_table, 0, sizeof(device_table));

	device_register(INODE_MAJOR_STDIN,  "stdin",  device_stdin_read,  NULL);
	device_register(INODE_MAJOR_STDOUT, "stdout", NULL,               device_stdout_write);
	device_register(INODE_MAJOR_STDERR, "stderr", NULL,               device_stderr_write);
	device_register(INODE_MAJOR_ZERO,   "zero",   device_zero_read,   NULL);
	device_register(INODE_MAJOR_NULL,   "null",   device_null_read,   device_null_write);
	device_register(INODE_MAJOR_GPT0,   "gpt0",   NULL,               device_gpt0_write);

	/* /dev目录 */
	inode_t *ip = path_to_inode("/dev");
	if (ip == NULL)
		ip = path_create_inode("/dev", INODE_TYPE_DIR, INODE_MAJOR_DEFAULT, INODE_MINOR_DEFAULT);
	assert(ip != NULL, "device_init: create /dev fail");
	inode_put(ip);

	/* /dev下的各个设备文件 */
	char path[MAXLEN_FILENAME + 8];
	for (uint32 major = INODE_MAJOR_STDIN; major <= INODE_MAJOR_GPT0; major++) {
		memmove(path, "/dev/", 5);
		memmove(path + 5, device_table[major].name, strlen(device_table[major].name) + 1);

		ip = path_to_inode(path);
		if (ip == NULL)
			ip = path_create_inode(path, INODE_TYPE_DIVICE, major, INODE_MINOR_DEFAULT);
		assert(ip != NULL, "device_init: create device file fail");
		inode_put(ip);
	}
}

/*
	检查设备文件的合法性: major必须是已注册的设备, 且设备支持请求的读/写方式
	(例如/dev/stdout不能以可读方式打开)
*/
bool device_open_check(uint16 major, uint32 open_mode)
{
	if (major >= N_DEVICE || device_table[major].name[0] == '\0')
		return false;
	if ((open_mode & FILE_OPEN_READ) && device_table[major].read == NULL)
		return false;
	if ((open_mode & FILE_OPEN_WRITE) && device_table[major].write == NULL)
		return false;
	return true;
}

/* 从设备文件中读取数据 */
uint32 device_read_data(uint16 major, uint32 len, uint64 dst, bool is_user_dst)
{
	if (major >= N_DEVICE || device_table[major].read == NULL)
		return 0;
	return device_table[major].read(len, dst, is_user_dst);
}

/* 向设备文件写入数据 */
uint32 device_write_data(uint16 major, uint32 len, uint64 src, bool is_user_src)
{
	if (major >= N_DEVICE || device_table[major].write == NULL)
		return 0;
	return device_table[major].write(len, src, is_user_src);
}
