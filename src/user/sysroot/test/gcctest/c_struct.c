/* 结构体、联合、枚举、typedef: 成员布局与对齐、嵌套、指针访问、赋值复制、自引用链表 */
#include "check.h"
#include <stddef.h>
#include <stdlib.h>

struct point {
	int x, y;
};

struct mixed {
	char c;
	long l;
	short s;
	int i;
	char tail;
};

typedef struct node {
	int val;
	struct node *next;
} Node;

union word {
	unsigned int u;
	unsigned char b[4];
	short h[2];
};

enum color { RED, GREEN = 5, BLUE, LAST = BLUE + 10 };

struct with_array {
	int n;
	char name[10];
	struct point pts[2];
};

struct point origin = {0, 0};
struct point *gcl = &(struct point){3, 4};   /* 函数外的复合字面量是匿名全局变量 */
struct point corner = {3, 4};
struct with_array wa = {2, "ab", {{1, 2}, {3, 4}}};

static int manhattan(struct point *p)
{
	return p->x + p->y;
}

static Node *push(Node *head, int v)
{
	Node *n = malloc(sizeof(Node));
	n->val = v;
	n->next = head;
	return n;
}

struct anon {
	int kind;
	union {
		int i;
		long l;
	};
	struct {
		char a, b;
	};
};

struct flex {
	int n;
	int data[];
};

/* 结构体按值传递和返回 */
struct big {
	long a, b, c, d, e;
	char tag[3];
};

static struct point make_point(int x, int y)
{
	struct point p = {x, y};
	return p;
}

static struct point add_points(struct point p, struct point q)
{
	p.x += q.x;     /* 修改的是副本, 调用者的变量不变 */
	p.y += q.y;
	return p;
}

static long sum_big(struct big b, int scale)
{
	b.a *= scale;
	return b.a + b.b + b.c + b.d + b.e + b.tag[1];
}

static struct big make_big(long base)
{
	struct big b;
	b.a = base;
	b.b = base * 2;
	b.c = base * 3;
	b.d = base * 4;
	b.e = base * 5;
	b.tag[0] = 'x';
	b.tag[1] = 'y';
	b.tag[2] = 0;
	return b;
}

static union word make_word(unsigned v)
{
	union word w;
	w.u = v;
	return w;
}

int main(void)
{
	struct point p;
	p.x = 3;
	p.y = -1;
	CHECK(p.x + p.y, 2);
	CHECK(sizeof(struct point), 8);
	CHECK(manhattan(&corner), 7);

	CHECK(sizeof(struct mixed), 32);
	CHECK(offsetof(struct mixed, l), 8);
	CHECK(offsetof(struct mixed, s), 16);
	CHECK(offsetof(struct mixed, i), 20);
	CHECK(offsetof(struct mixed, tail), 24);
	CHECK(_Alignof(struct mixed), 8);

	struct point q = corner;
	q.x = 100;
	CHECK(corner.x, 3);
	CHECK(q.x, 100);
	CHECK(q.y, 4);
	q = origin;
	CHECK(q.x + q.y, 0);

	struct point *pp = &p;
	pp->x = 9;
	CHECK(p.x, 9);
	CHECK((*pp).y, -1);

	CHECK(wa.n, 2);
	CHECK(wa.name[1], 'b');
	CHECK(wa.name[2], 0);
	CHECK(wa.pts[1].y, 4);
	CHECK(sizeof(wa), 32);
	struct with_array wb = wa;
	wb.pts[0].x = 50;
	CHECK(wa.pts[0].x, 1);
	CHECK(wb.pts[0].x, 50);
	CHECK(wb.name[0], 'a');

	struct point arr[3] = {{1, 2}, {3, 4}, [2] = {.y = 6, .x = 5}};
	CHECK(arr[2].x, 5);
	CHECK(arr[2].y, 6);
	CHECK(arr[1].x * arr[1].y, 12);

	union word w;
	w.u = 0x11223344;
	CHECK(w.b[0], 0x44);
	CHECK(w.b[3], 0x11);
	CHECK(w.h[1], 0x1122);
	CHECK(sizeof(w), 4);

	CHECK(RED, 0);
	CHECK(GREEN, 5);
	CHECK(BLUE, 6);
	CHECK(LAST, 16);
	enum color col = BLUE;
	CHECK(col == 6, 1);
	CHECK(sizeof(col), 4);

	Node *list = NULL;
	for (int i = 1; i <= 5; i++)
		list = push(list, i * i);
	int total = 0, count = 0;
	for (Node *n = list; n; n = n->next) {
		total += n->val;
		count++;
	}
	CHECK(total, 55);
	CHECK(count, 5);
	CHECK(list->val, 25);
	CHECK(list->next->next->val, 9);

	struct anon an;
	an.kind = 1;
	an.l = 0x100000002L;
	an.a = 'x';
	an.b = 'y';
	CHECK(an.i, 2);
	CHECK(an.b, 'y');
	CHECK(sizeof(struct anon), 24);

	struct flex *f = malloc(sizeof(struct flex) + 3 * sizeof(int));
	f->n = 3;
	for (int i = 0; i < 3; i++)
		f->data[i] = i + 10;
	CHECK(f->data[2], 12);
	CHECK(sizeof(struct flex), 4);

	struct point m = make_point(3, 4);
	CHECK(m.x * 10 + m.y, 34);
	struct point n2 = add_points(m, make_point(10, 20));
	CHECK(n2.x, 13);
	CHECK(n2.y, 24);
	CHECK(m.x, 3);
	CHECK(make_point(7, 8).y, 8);
	CHECK(add_points(make_point(1, 1), add_points(m, m)).x, 7);
	struct big bg = make_big(1);
	CHECK(bg.e, 5);
	CHECK(sum_big(bg, 10), 10 + 2 + 3 + 4 + 5 + 'y');
	CHECK(bg.a, 1);
	CHECK(sum_big(make_big(2), 1), 30 + 'y');
	CHECK(make_word(0x01020304).b[0], 4);
	struct point (*pf)(int, int) = make_point;
	CHECK(pf(5, 6).x, 5);

	/* 复合字面量 */
	CHECK(add_points((struct point){1, 2}, (struct point){.y = 5}).y, 7);
	struct point *cp = &(struct point){8, 9};
	CHECK(cp->x + cp->y, 17);
	int *ia = (int[]){10, 20, 30};
	CHECK(ia[2], 30);
	CHECK(sizeof((int[]){1, 2, 3}), 12);
	CHECK(gcl->y, 4);

	typedef int myint;
	myint mi = 3;
	typedef struct point Pt;
	Pt pt = {mi, mi * 2};
	CHECK(pt.y, 6);

	struct { int a; char b; } local = {1, 2};
	CHECK(local.a + local.b, 3);
	CHECK(sizeof(local), 8);
	DONE();
}
