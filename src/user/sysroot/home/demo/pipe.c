/*
 * pipe.c: 进程与管道演示 —— 父进程fork出两个子进程, 用管道把它们串起来:
 *   生产者: 把 2..N 写进管道1
 *   筛选者: 从管道1读数, 只把素数写进管道2
 *   父进程: 从管道2读出所有素数, 最后用waitpid收集两个子进程的退出码
 * 用法: gcc /home/demo/pipe.c -o pipe && ./pipe [N]
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int is_prime(int n)
{
	if (n < 2)
		return 0;
	for (int d = 2; d * d <= n; d++)
		if (n % d == 0)
			return 0;
	return 1;
}

int main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 100;
	int p1[2], p2[2];
	if (pipe(p1) < 0 || pipe(p2) < 0) {
		perror("pipe");
		return 1;
	}

	pid_t producer = fork();
	if (producer == 0) {
		close(p1[0]);
		close(p2[0]);
		close(p2[1]);
		for (int i = 2; i <= n; i++)
			write(p1[1], &i, sizeof(i));
		close(p1[1]);
		exit(n - 1);   /* 退出码: 产生了多少个数 */
	}

	pid_t filter = fork();
	if (filter == 0) {
		close(p1[1]);
		close(p2[0]);
		int v, kept = 0;
		while (read(p1[0], &v, sizeof(v)) == sizeof(v)) {
			if (is_prime(v)) {
				write(p2[1], &v, sizeof(v));
				kept++;
			}
		}
		close(p2[1]);
		exit(kept);
	}

	close(p1[0]);
	close(p1[1]);
	close(p2[1]);
	int v, count = 0;
	long sum = 0;
	printf("primes up to %d:", n);
	while (read(p2[0], &v, sizeof(v)) == sizeof(v)) {
		if (count < 30)
			printf(" %d", v);
		count++;
		sum += v;
	}
	printf("%s\n", count > 30 ? " ..." : "");
	close(p2[0]);

	int st1, st2;
	waitpid(producer, &st1, 0);
	waitpid(filter, &st2, 0);
	printf("producer sent %d numbers, filter kept %d, parent got %d (sum %ld)\n",
	       WEXITSTATUS(st1), WEXITSTATUS(st2), count, sum);
	return 0;
}
