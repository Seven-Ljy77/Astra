/* errno.h (Astra libc): Astra的系统调用失败时只返回-1, 这里按调用的种类给出近似的错误码 */
#ifndef _ERRNO_H
#define _ERRNO_H

extern int errno;
#define EPERM   1
#define ENOENT  2
#define EIO     5
#define EBADF   9
#define ECHILD  10
#define ENOMEM  12
#define EEXIST  17
#define ENOTDIR 20
#define EINVAL  22
#define ERANGE  34

#endif
