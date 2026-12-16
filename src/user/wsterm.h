/*
 * 来源: 本项目原创，拓展十八（网页终端）。GPL v2。
 */
/* code的网页终端: 通过WebSocket把浏览器和一个伪终端连起来 (实现在wsterm.c) */
#ifndef __WSTERM_H__
#define __WSTERM_H__
#include "http.h"

#define TERM_MAX 4 // 同时打开的网页终端数

/* 处理GET /term: 检查后升级为WebSocket, 运行一个sh直到任何一方结束; listener是服务器的进程号, 不返回 */
void term_serve(int listener, netaddr_t *from);
#endif
