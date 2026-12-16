/*
 * orbit.c: 用万有引力模拟太阳、地球、木星的运动, 每隔一段时间输出地球的位置和系统的总能量
 * (总能量应当守恒, 它的变化反映了计算的误差)
 * 用法: gcc /home/demo/orbit.c -o orbit -lm && ./orbit [年数]        (用到数学库, 要加 -lm)
 *
 * 单位: 长度是天文单位 (日地距离), 时间是年, 质量以太阳为1; 这时引力常数 G = 4 * pi^2
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { double x, y; } Vec;
typedef struct { const char *name; double mass; Vec pos, vel; } Body;

/* 行星从x轴上开始, 以圆轨道的速度 2*pi/sqrt(r) 沿y方向运动 */
static Body bodies[] = {
	{"Sun", 1.0, {0, 0}, {0, 0}},
	{"Earth", 3.0e-6, {1.0, 0}, {0, 0}},
	{"Jupiter", 9.5e-4, {5.2, 0}, {0, 0}},
};
#define N (int)(sizeof(bodies) / sizeof(bodies[0]))

static Vec add(Vec a, Vec b, double k)   /* a + k*b */
{
	return (Vec){a.x + k * b.x, a.y + k * b.y};
}

static Vec gravity(int i)                /* 其他天体对第i个天体产生的加速度 */
{
	Vec acc = {0, 0};
	for (int j = 0; j < N; j++) {
		if (j == i)
			continue;
		Vec d = add(bodies[j].pos, bodies[i].pos, -1);
		double r = hypot(d.x, d.y);
		acc = add(acc, d, 4 * M_PI * M_PI * bodies[j].mass / (r * r * r));
	}
	return acc;
}

static double energy(void)
{
	double e = 0;
	for (int i = 0; i < N; i++) {
		Vec v = bodies[i].vel;
		e += bodies[i].mass * (v.x * v.x + v.y * v.y) / 2;
		for (int j = 0; j < i; j++) {
			Vec d = add(bodies[j].pos, bodies[i].pos, -1);
			e -= 4 * M_PI * M_PI * bodies[i].mass * bodies[j].mass / hypot(d.x, d.y);
		}
	}
	return e;
}

int main(int argc, char **argv)
{
	double years = argc > 1 ? atof(argv[1]) : 2;
	const int steps = 200;               /* 每年的步数 */
	const double dt = 1.0 / steps;
	for (int i = 1; i < N; i++) {
		bodies[i].vel.y = 2 * M_PI / sqrt(bodies[i].pos.x);
		bodies[0].vel.y -= bodies[i].mass * bodies[i].vel.y;   /* 总动量为0 */
	}
	double e0 = energy();
	printf("%6s %12s %12s %8s %16s\n", "year", "x", "y", "angle", "energy error");
	/* 蛙跳法: 速度走半步, 位置走一步, 速度再走半步 */
	for (int s = 0; s <= years * steps; s++) {
		if (s % (steps / 4) == 0) {
			Vec d = add(bodies[1].pos, bodies[0].pos, -1);
			printf("%6.2f %12.8f %12.8f %7.2f° %16.3e\n", s * dt, d.x, d.y,
			       atan2(d.y, d.x) * 180 / M_PI, (energy() - e0) / e0);
		}
		for (int i = 0; i < N; i++)
			bodies[i].vel = add(bodies[i].vel, gravity(i), dt / 2);
		for (int i = 0; i < N; i++)
			bodies[i].pos = add(bodies[i].pos, bodies[i].vel, dt);
		for (int i = 0; i < N; i++)
			bodies[i].vel = add(bodies[i].vel, gravity(i), dt / 2);
	}
	return 0;
}
