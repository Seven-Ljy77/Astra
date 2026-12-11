/*
 * 来源: 本项目原创，拓展二/拓展四（用户态工具）。GPL v2。
 */
/*
 * df: 显示文件系统的容量 (数据块, 单位KB) 和inode使用情况
 */
#include "help.h"

void main(int argc, char *argv[])
{
	statfs_t st;
	if (sys_statfs(&st) != 0) {
		fprintf(STDERR, "df: failed\n");
		sys_exit(1);
	}
	int kb = st.block_size / 1024;
	uint32 used = st.total_blocks - st.free_blocks;
	uint32 iused = st.total_inodes - st.free_inodes;

	fprintf(STDOUT, "Filesystem     1K-blocks      Used Available Use%%   Inodes  IUsed   IFree Mounted on\n");
	put_col(STDOUT, "virtio-disk", 11);
	put_num(STDOUT, (int)(st.total_blocks * kb), 14);
	put_num(STDOUT, (int)(used * kb), 10);
	put_num(STDOUT, (int)(st.free_blocks * kb), 10);
	put_num(STDOUT, (int)((uint64)used * 100 / st.total_blocks), 4);
	fprintf(STDOUT, "%%");
	put_num(STDOUT, (int)st.total_inodes, 9);
	put_num(STDOUT, (int)iused, 7);
	put_num(STDOUT, (int)st.free_inodes, 8);
	fprintf(STDOUT, " /\n");
	sys_exit(0);
}
