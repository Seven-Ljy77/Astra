/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab1 引入），GPL v2。
 * 本项目基本保持原样。
 */
#include "mod.h"

static cpu_t cpus[NCPU];

cpu_t *mycpu(void)
{
    int hartid = r_tp();
    return &cpus[hartid];
}

int mycpuid(void)
{
    int hartid = r_tp();
    return hartid;
}
proc_t *myproc(void)
{
    int hartid = r_tp();
    return cpus[hartid].proc;
}