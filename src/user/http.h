/*
 * 来源: 本项目原创，拓展十五（网络）、拓展十七（浏览器编辑器）。GPL v2。
 */
/*
 * 网页服务器的公用部分, 由 httpd 和 code 使用 (实现在http.c)
 * 每个连接由一个子进程处理, 只回答一个请求 (HTTP/1.0), 所以下面的状态都是全局变量
 */
#ifndef __HTTP_H__
#define __HTTP_H__
#include "help.h"

#define HTTP_BUF 8192            // 请求行与头部的最大长度 (浏览器可能带上本机其他网站的Cookie)
extern char http_buf[HTTP_BUF];  // 请求头部; 处理完头部之后可以当作普通的缓冲区使用
extern char http_method[16];
extern char http_url[512];       // 已经解码, 没有?后面的部分
extern int http_conn;

/* 监听port, 对每个连接fork一个子进程, 读入请求后调用handler; 不返回 */
void http_server(char *name, int port, void (*handler)(netaddr_t *from));
void http_close_all(void);                   // 子进程里关掉连接和服务器内部用的文件 (执行别的程序之前)
char *http_header(char *name);               // 请求头部里的一项, 没有返回NULL (结果在下次调用前有效)
int http_body_length(void);                  // 请求正文的长度, 没有或不合法返回-1
int http_body_read(void *dst, uint32 len);   // 读正文, 返回读到的字节数; 正文结束返回0, 出错返回-1

/* 回答: put系列先攒在缓冲里, flush发送; 发送失败 (对方已经离开) 时进程直接退出 */
void http_flush(void);
void put(char *s);
void put_uint(uint32 n);
void put_json(char *s);                      // 带引号的JSON字符串
void put_header(char *status, char *type);   // 状态行与常用的头部, 调用者再补上其他头部和空行
void http_finish(void);                      // 发完并结束进程
void http_error(char *status);               // 回答一个错误并结束进程
void http_send_file(int fd, uint32 size);    // 把文件内容作为正文发送

#define PYTHON_SOURCE 1
#define C_SOURCE 2
int http_source_type(char *path);            // 能运行的源文件: 按扩展名判断, 其他的返回0

/*
 * 编译 (Python不需要) 并运行一个源文件, 边运行边把输出作为回答发送, 然后结束进程
 *   args    传给程序的参数, args[0]是程序看到的自己的名字, 以NULL结尾
 *   lib     传给gcc的库选项, 可以是NULL
 *   input   作为标准输入的文件, 运行后删除; NULL表示没有输入
 *   ticks   编译和运行各自的时间限制; 浏览器断开连接时也会终止程序
 *   output  最多返回的字节数
 * 正文的最后一行是总结: [compile N ms, run N ms, exit N]
 */
void http_run_source(char *src, char **args, char *lib, char *input, uint32 ticks, uint32 output);
void http_temp_name(char *dst, char *suffix); // 根目录下的临时文件名, 每个进程不同
#endif
