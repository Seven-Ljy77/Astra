/* libc: printf/sprintf格式化、字符串函数、ctype、strtol、malloc/realloc/free、rand、sscanf */
#include "check.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char buf[256];

#define FMT(...) (sprintf(buf, __VA_ARGS__), buf)
#define SEQ(a, b) CHECK(strcmp(a, b), 0)

int main(void)
{
	SEQ(FMT("%d", -42), "-42");
	SEQ(FMT("%5d|%-5d|%05d", 42, 42, 42), "   42|42   |00042");
	SEQ(FMT("%x %X %o %#x %#o", 255, 255, 8, 255, 8), "ff FF 10 0xff 010");
	SEQ(FMT("%u", 4294967295u), "4294967295");
	SEQ(FMT("%ld", -9223372036854775807L - 1), "-9223372036854775808");
	SEQ(FMT("%lu", 18446744073709551615ul), "18446744073709551615");
	SEQ(FMT("%lx", 0xdeadbeefcafeL), "deadbeefcafe");
	SEQ(FMT("%s|%10s|%-6s|%.2s", "ab", "right", "left", "trunc"), "ab|     right|left  |tr");
	SEQ(FMT("%c%c%c", 'a', 'b', 'c'), "abc");
	SEQ(FMT("%%|%+d|% d", 5, 5), "%|+5| 5");
	SEQ(FMT("%.3d|%8.3d", 7, -7), "007|    -007");
	SEQ(FMT("%*d|%-*d|", 4, 1, 3, 2), "   1|2  |");
	SEQ(FMT("%hhd %hd", 300, 70000), "44 4464");
	SEQ(FMT("%p", (void *)0x1234), "0x1234");
	CHECK(snprintf(buf, 4, "abcdef"), 6);
	SEQ(buf, "abc");

	CHECK(strlen("hello"), 5);
	CHECK(strlen(""), 0);
	CHECK(strcmp("abc", "abd") < 0, 1);
	CHECK(strcmp("b", "a") > 0, 1);
	CHECK(strncmp("abcx", "abcy", 3), 0);
	char s[32];
	strcpy(s, "foo");
	strcat(s, "bar");
	SEQ(s, "foobar");
	strncat(s, "bazqux", 3);
	SEQ(s, "foobarbaz");
	CHECK(strchr(s, 'b') - s, 3);
	CHECK(strrchr(s, 'b') - s, 6);
	CHECK(strchr(s, 'z') - s, 8);
	CHECK(strchr(s, 'q') == 0, 1);
	CHECK(strstr(s, "arb") - s, 4);
	CHECK(strstr(s, "xyz") == 0, 1);
	CHECK(strspn("aabbc", "ab"), 4);
	CHECK(strcspn("hello world", " "), 5);
	char *d = strdup("dup");
	SEQ(d, "dup");
	free(d);
	memset(s, 'x', 5);
	s[5] = 0;
	SEQ(s, "xxxxx");
	char m[10] = "123456789";
	memmove(m + 2, m, 5);
	SEQ(m, "121234589");
	memcpy(m, "ab", 2);
	SEQ(m, "ab1234589");
	CHECK(memcmp("abc", "abd", 2), 0);
	CHECK(memcmp("abc", "abd", 3) < 0, 1);
	char tok[] = "  one, two,,three ";
	char *t1 = strtok(tok, " ,");
	char *t2 = strtok(NULL, " ,");
	char *t3 = strtok(NULL, " ,");
	SEQ(t1, "one");
	SEQ(t2, "two");
	SEQ(t3, "three");
	CHECK(strtok(NULL, " ,") == 0, 1);

	CHECK(!!isdigit('5'), 1);
	CHECK(isdigit('a'), 0);
	CHECK(!!isalpha('Z'), 1);
	CHECK(!!isspace('\t'), 1);
	CHECK(toupper('q'), 'Q');
	CHECK(tolower('Q'), 'q');
	CHECK(!!isxdigit('F'), 1);
	CHECK(!!ispunct('!'), 1);

	CHECK(atoi("  -123abc"), -123);
	CHECK(strtol("0x1f", 0, 0), 31);
	CHECK(strtol("077", 0, 0), 63);
	CHECK(strtol("z", 0, 36), 35);
	char *end;
	CHECK(strtol("42rest", &end, 10), 42);
	SEQ(end, "rest");
	CHECK(strtoul("4294967296", 0, 10), 4294967296L);
	CHECK(abs(-5), 5);
	CHECK(labs(-5000000000L), 5000000000L);

	int a, b;
	char word[16];
	CHECK(sscanf("12 -34 hello", "%d %d %s", &a, &b, word), 3);
	CHECK(a, 12);
	CHECK(b, -34);
	SEQ(word, "hello");
	unsigned x;
	CHECK(sscanf("ff", "%x", &x), 1);
	CHECK(x, 255);
	CHECK(sscanf("a=5", "a=%d", &a), 1);
	CHECK(a, 5);

	/* malloc: 大量分配与释放, 内容不互相覆盖 */
	int *ptrs[50];
	for (int i = 0; i < 50; i++) {
		ptrs[i] = malloc((i + 1) * sizeof(int));
		for (int j = 0; j <= i; j++)
			ptrs[i][j] = i;
	}
	int ok = 1;
	for (int i = 0; i < 50; i++)
		for (int j = 0; j <= i; j++)
			if (ptrs[i][j] != i)
				ok = 0;
	CHECK(ok, 1);
	for (int i = 0; i < 50; i += 2)
		free(ptrs[i]);
	int *big = malloc(100000 * sizeof(int));
	CHECK(big != 0, 1);
	for (int i = 0; i < 100000; i++)
		big[i] = i;
	CHECK(big[99999], 99999);
	big = realloc(big, 200000 * sizeof(int));
	CHECK(big[12345], 12345);
	free(big);
	for (int i = 1; i < 50; i += 2)
		free(ptrs[i]);
	int *z = calloc(10, sizeof(int));
	CHECK(z[9], 0);

	srand(1);
	int r1 = rand();
	srand(1);
	CHECK(rand(), r1);
	CHECK(r1 >= 0 && r1 <= RAND_MAX, 1);

	/* rename: 同一个文件什么都不做; 源文件不存在时不能删掉目标 */
	FILE *f = fopen("/rn", "w");
	fputs("keep", f);
	fclose(f);
	CHECK(rename("/rn", "/rn"), 0);
	CHECK(rename("/rn", "//rn"), 0);
	CHECK(rename("/no_such_file", "/rn"), -1);
	char got[64] = {0};
	f = fopen("/rn", "r");
	CHECK(f != 0, 1);
	if (f) {
		fgets(got, sizeof(got), f);
		fclose(f);
	}
	SEQ(got, "keep");
	unlink("/rn");

	/*
		stderr: 一次fprintf/fwrite只能是一次write (内核给每次write加"ERROR: "前缀)
		子进程先阻塞在管道上, 第一次read拿到的就是第一次write的内容
	*/
	for (int k = 0; k < 2; k++) {
		int fds[2];
		CHECK(pipe(fds), 0);
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0) {
			close(fds[1]);
			_exit(read(fds[0], got, sizeof(got)) == 18 ? 0 : 1);
		}
		close(fds[0]);
		usleep(300000);
		int save = dup(2);
		dup2(fds[1], 2);
		if (k == 0)
			fprintf(stderr, "value=%d name=%s\n", 42, "abc");
		else
			fwrite("value=42 name=abc\n", 1, 18, stderr);
		dup2(save, 2);
		close(save);
		close(fds[1]);
		int status = -1;
		waitpid(pid, &status, 0);
		CHECK(status, 0);
	}
	DONE();
}
