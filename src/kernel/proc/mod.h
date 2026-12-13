#pragma once
// 进程模块: fs_init在proc_return中调用, 因此需要引入文件系统模块
// (本文件内容不能与syscall/mod.h完全相同, 否则GCC的#pragma once可能把两者当成同一个文件)
#include "type.h"
#include "method.h"
#include "../lib/mod.h"
#include "../mem/mod.h"
#include "../fs/mod.h"