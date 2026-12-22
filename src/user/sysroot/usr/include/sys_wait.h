/* sys/wait.h (Astra libc): 程序里写 #include <sys/wait.h> 时会找到这个文件 */
#include <unistd.h>

/* Astra的退出码直接就是exit的参数; 被信号终止时是 128+信号号 */
#define WIFEXITED(s)   ((s) >= 0 && (s) < 128)
#define WEXITSTATUS(s) ((s) & 0xff)
#define WIFSIGNALED(s) ((s) > 128 && (s) < 128 + 32)
#define WTERMSIG(s)    ((s) - 128)
