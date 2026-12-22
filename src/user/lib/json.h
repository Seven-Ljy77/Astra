/*
 * 来源: 本项目原创，拓展十九（编程助手 astracode）。GPL v2。
 */
#ifndef __JSON_H__
#define __JSON_H__

#include "help.h"

/*
 * 只读的JSON查询: 不建语法树, 用指向原文的指针表示一个值, 需要时再向后扫描
 * 除json_valid以外, 其他函数都要求整段文本已经用json_valid检查过
 */
int   json_valid(char *s);                       // 整个字符串恰好是一个合法的值
char *json_end(char *p);                         // 跳过一个值, 返回它后面的位置; 不合法返回NULL
char *json_get(char *obj, char *key);            // 对象的成员; 不是对象或没有这个成员返回NULL
char *json_item(char *arr, int i);               // 数组的第i项; 不是数组或没有这一项返回NULL
int   json_str(char *p, char *dst, uint32 size); // 解码字符串(UTF-8, 以\0结尾), 返回长度; 不是字符串返回-1, 放不下返回-2

/* 把一段字节写成带引号的JSON字符串 (不是合法UTF-8的字节写成'?'), 返回写入的长度; 放不下返回-1 */
int   json_quote(char *dst, uint32 size, char *src, uint32 len);

/* s处的UTF-8字符: 返回字节数并得到码点; 不合法或不完整返回0 */
int   utf8_decode(char *s, uint32 len, uint32 *cp);

#endif
