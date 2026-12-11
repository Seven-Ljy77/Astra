/*
 * 来源: ECNU-OSLAB-2026 课程框架（lab5 引入），GPL v2。
 * 框架给出了接口、数据结构与部分实现；标为 TODO 的部分由本项目在完成实验时实现，
 * 之后的修改与拓展由本项目完成，拓展部分在代码中以「Astra拓展」标出。
 */
#include "mod.h"

// mmap_region_node_t 仓库(单向链表) + 链表头节点(不可分配) + 保护仓库的自旋锁
static mmap_region_node_t node_list[N_MMAP];
static mmap_region_node_t list_head;
static spinlock_t list_lk;

// 初始化上述三个数据结构
void mmap_init()
{
    spinlock_init(&list_lk , (char *)"mmap_region_lk");
    list_head.next = node_list;
    for (int i=0 ; i<N_MMAP - 1 ; i++)
        node_list[i].next = &node_list[i+1];
    node_list[N_MMAP - 1].next = NULL;
}

// 从仓库申请一个 mmap_region_t
// 仓库空了则返回NULL (用户程序可以通过大量mmap耗尽它, 不能因此让内核panic)
mmap_region_t *mmap_region_alloc()
{
    spinlock_acquire(&list_lk);

    if (list_head.next == NULL) {
        spinlock_release(&list_lk);
        return NULL;
    }

    mmap_region_t *mmap_region = &(list_head.next->mmap);
    list_head.next = list_head.next->next;

    spinlock_release(&list_lk);

    return mmap_region;
}

// 向仓库归还一个 mmap_region_t
void mmap_region_free(mmap_region_t *mmap)
{
    spinlock_acquire(&list_lk);

    /*
     *  !!! 这一行很重要
     *  因为 mmap 字段是 mmap_region_node_t 结构体类型的第一个字段，因此申请时返回的 mmap_region 地址，其实也就是其所存在的 ，mmap_region_node 节点的地址
     *  因此回收时也只需要把这个地址重新插入链表即可
     */
    mmap_region_node_t *node = (mmap_region_node_t *)mmap;
    node->next = list_head.next;
    list_head.next = node;

    spinlock_release(&list_lk);
}

// 输出可用的 mmap_region_node_t 链
// for debug
void mmap_show_nodelist()
{
    spinlock_acquire(&list_lk);

    mmap_region_node_t *tmp = list_head.next;
    int node = 0, index = 0;
    while (tmp)
    {
        index = tmp - &(node_list[0]);
        printf("node %d index = %d\n", node++, index);
        tmp = tmp->next;
    }

    spinlock_release(&list_lk);
}