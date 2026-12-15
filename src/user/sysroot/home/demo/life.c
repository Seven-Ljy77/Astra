/*
 * life.c: 康威生命游戏 —— 在 40x20 的环形棋盘上演化一个"滑翔机"和一个"振荡器", 打印若干代
 * 用法: gcc /home/demo/life.c -o life && ./life [代数]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 40
#define H 20

static char grid[H][W], next[H][W];

static int neighbors(int y, int x)
{
	int n = 0;
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++)
			if (dy || dx)
				n += grid[(y + dy + H) % H][(x + dx + W) % W];
	return n;
}

static void step(void)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			int n = neighbors(y, x);
			next[y][x] = n == 3 || (n == 2 && grid[y][x]);
		}
	memcpy(grid, next, sizeof(grid));
}

static void show(int gen)
{
	int alive = 0;
	char row[W + 1];
	printf("generation %d\n", gen);
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			row[x] = grid[y][x] ? '#' : '.';
			alive += grid[y][x];
		}
		row[W] = 0;
		puts(row);
	}
	printf("%d cells alive\n", alive);
}

int main(int argc, char **argv)
{
	int gens = argc > 1 ? atoi(argv[1]) : 4;
	/* 滑翔机 */
	grid[1][2] = grid[2][3] = grid[3][1] = grid[3][2] = grid[3][3] = 1;
	/* 闪烁的振荡器 */
	grid[10][20] = grid[10][21] = grid[10][22] = 1;
	show(0);
	for (int g = 1; g <= gens; g++) {
		step();
		if (g == gens)
			show(g);
	}
	return 0;
}
