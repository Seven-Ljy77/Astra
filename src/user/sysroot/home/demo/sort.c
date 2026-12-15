/*
 * sort.c: 排序算法演示 —— 同一组随机数用 快速排序(libc的qsort)、归并排序(链表)、堆排序 各排一遍,
 * 比较结果是否一致, 并统计比较次数
 * 用法: gcc /home/demo/sort.c -o sort && ./sort [个数]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long compares;

static int cmp_int(const void *a, const void *b)
{
	int x = *(const int *)a, y = *(const int *)b;
	compares++;
	return (x > y) - (x < y);
}

/* 链表归并排序 */
struct node {
	int val;
	struct node *next;
};

static struct node *merge(struct node *a, struct node *b)
{
	struct node head, *tail = &head;
	while (a && b) {
		compares++;
		if (a->val <= b->val) {
			tail->next = a;
			a = a->next;
		} else {
			tail->next = b;
			b = b->next;
		}
		tail = tail->next;
	}
	tail->next = a ? a : b;
	return head.next;
}

static struct node *merge_sort(struct node *list)
{
	if (!list || !list->next)
		return list;
	/* 快慢指针找中点 */
	struct node *slow = list, *fast = list->next;
	while (fast && fast->next) {
		slow = slow->next;
		fast = fast->next->next;
	}
	struct node *second = slow->next;
	slow->next = NULL;
	return merge(merge_sort(list), merge_sort(second));
}

/* 堆排序 */
static void sift_down(int *a, int n, int i)
{
	for (;;) {
		int big = i, l = 2 * i + 1, r = 2 * i + 2;
		if (l < n && (compares++, a[l] > a[big]))
			big = l;
		if (r < n && (compares++, a[r] > a[big]))
			big = r;
		if (big == i)
			return;
		int t = a[i];
		a[i] = a[big];
		a[big] = t;
		i = big;
	}
}

static void heap_sort(int *a, int n)
{
	for (int i = n / 2 - 1; i >= 0; i--)
		sift_down(a, n, i);
	for (int end = n - 1; end > 0; end--) {
		int t = a[0];
		a[0] = a[end];
		a[end] = t;
		sift_down(a, end, 0);
	}
}

int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 2000;
	if (n <= 0) {
		fprintf(stderr, "usage: %s [count]\n", argv[0]);
		return 1;
	}
	int *orig = malloc(n * sizeof(int));
	int *a = malloc(n * sizeof(int));
	int *h = malloc(n * sizeof(int));
	struct node *nodes = malloc(n * sizeof(struct node));
	srand(2026);
	for (int i = 0; i < n; i++)
		orig[i] = rand() % 100000;

	memcpy(a, orig, n * sizeof(int));
	compares = 0;
	qsort(a, n, sizeof(int), cmp_int);
	printf("quick sort: %ld compares\n", compares);

	for (int i = 0; i < n; i++) {
		nodes[i].val = orig[i];
		nodes[i].next = i + 1 < n ? &nodes[i + 1] : NULL;
	}
	compares = 0;
	struct node *list = merge_sort(&nodes[0]);
	printf("merge sort: %ld compares\n", compares);

	memcpy(h, orig, n * sizeof(int));
	compares = 0;
	heap_sort(h, n);
	printf("heap sort:  %ld compares\n", compares);

	int same = 1;
	struct node *p = list;
	for (int i = 0; i < n; i++, p = p->next) {
		if (a[i] != h[i] || a[i] != p->val)
			same = 0;
		if (i > 0 && a[i - 1] > a[i])
			same = 0;
	}
	printf("%d numbers, min %d, median %d, max %d\n", n, a[0], a[n / 2], a[n - 1]);
	printf("results %s\n", same ? "agree" : "DIFFER");
	return same ? 0 : 1;
}
