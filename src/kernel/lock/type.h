/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 本项目基本保持原样。
 */
#pragma once
#include "../arch/type.h"

/* 自旋锁 */
typedef struct spinlock
{
    int locked; // 是否上锁
    char *name; // 锁的名字
    int cpuid;  // 持有该锁的CPU
} spinlock_t;

/* 睡眠锁 */
typedef struct sleeplock
{
    spinlock_t lock; // 保护下面的字段
    int locked;      // 是否上锁
    char *name;      // 锁的名字
    int pid;         // 持有该锁的进程ID
    int waiters;     // 正在等待这把锁的进程数 (Astra拓展)
} sleeplock_t;
