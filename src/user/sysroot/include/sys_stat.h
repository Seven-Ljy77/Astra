/* sys/stat.h (Astra libc): 只提供 mkdir 和 文件大小/类型 */
#ifndef _SYS_STAT_H
#define _SYS_STAT_H

struct stat {
	int st_mode;      /* S_IFREG 或 S_IFDIR */
	int st_nlink;
	long st_size;
	int st_ino;
};
#define S_IFREG 0100000
#define S_IFDIR 0040000
#define S_ISREG(m) (((m) & 0170000) == S_IFREG)
#define S_ISDIR(m) (((m) & 0170000) == S_IFDIR)

int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *path, int mode);

#endif
