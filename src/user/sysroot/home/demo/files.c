/*
 * files.c: 文件读写演示 —— fopen/fprintf 写文件, fgets 逐行读回, 追加写, fseek/ftell 随机访问, 统计行数和单词数
 * 用法: gcc /home/demo/files.c -o files && ./files
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define PATH "demo_files.txt"

int main(void)
{
	FILE *fp = fopen(PATH, "w");
	if (!fp) {
		perror("fopen");
		return 1;
	}
	const char *animals[] = {"cat", "dog", "bird", "fish", "horse"};
	for (int i = 0; i < 5; i++)
		fprintf(fp, "%d: the %s has %d legs\n", i + 1, animals[i], i == 2 ? 2 : i == 3 ? 0 : 4);
	fclose(fp);

	fp = fopen(PATH, "a");
	fputs("6: appended line\n", fp);
	fclose(fp);

	fp = fopen(PATH, "r");
	char line[128];
	int lines = 0, words = 0, chars = 0;
	while (fgets(line, sizeof(line), fp)) {
		lines++;
		chars += strlen(line);
		int in_word = 0;
		for (char *p = line; *p; p++) {
			if (isspace(*p))
				in_word = 0;
			else if (!in_word) {
				in_word = 1;
				words++;
			}
		}
		printf("read: %s", line);
	}
	printf("%d lines, %d words, %d chars\n", lines, words, chars);

	/* 随机访问: 跳到第3行开头再读一行 */
	fseek(fp, 0, SEEK_SET);
	fgets(line, sizeof(line), fp);
	fgets(line, sizeof(line), fp);
	long pos = ftell(fp);
	fseek(fp, 0, SEEK_END);
	long size = ftell(fp);
	fseek(fp, pos, SEEK_SET);
	fgets(line, sizeof(line), fp);
	printf("line 3 starts at offset %ld of %ld: %s", pos, size, line);
	fclose(fp);

	if (remove(PATH) == 0 && !fopen(PATH, "r"))
		printf("removed %s\n", PATH);
	return 0;
}
