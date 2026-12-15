/*
 * wordfreq.c: 单词频率统计 —— 从文件或标准输入读入文本, 用哈希表统计每个单词出现的次数, 按次数排序输出前若干名
 * 用法: gcc /home/demo/wordfreq.c -o wordfreq && ./wordfreq /home/demo/wordfreq.c
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct entry {
	char *word;
	int count;
	struct entry *next;
} Entry;

#define NBUCKET 256
static Entry *table[NBUCKET];
static int nwords;

/* FNV-1a 哈希 */
static unsigned hash(const char *s)
{
	unsigned h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (unsigned char)*s) * 16777619u;
	return h;
}

static void add_word(const char *w)
{
	unsigned b = hash(w) % NBUCKET;
	for (Entry *e = table[b]; e; e = e->next)
		if (strcmp(e->word, w) == 0) {
			e->count++;
			return;
		}
	Entry *e = malloc(sizeof(Entry));
	e->word = strdup(w);
	e->count = 1;
	e->next = table[b];
	table[b] = e;
	nwords++;
}

static int by_count(const void *a, const void *b)
{
	const Entry *x = *(Entry *const *)a, *y = *(Entry *const *)b;
	if (x->count != y->count)
		return y->count - x->count;
	return strcmp(x->word, y->word);
}

int main(int argc, char **argv)
{
	FILE *fp = stdin;
	if (argc > 1 && !(fp = fopen(argv[1], "r"))) {
		perror(argv[1]);
		return 1;
	}
	char word[64];
	int len = 0, total = 0, c;
	do {
		c = fgetc(fp);
		if (c != EOF && (isalnum(c) || c == '_')) {
			if (len < 63)
				word[len++] = (char)tolower(c);
		} else if (len > 0) {
			word[len] = 0;
			add_word(word);
			total++;
			len = 0;
		}
	} while (c != EOF);

	Entry **all = malloc(nwords * sizeof(Entry *));
	int k = 0;
	for (int i = 0; i < NBUCKET; i++)
		for (Entry *e = table[i]; e; e = e->next)
			all[k++] = e;
	qsort(all, nwords, sizeof(Entry *), by_count);
	printf("%d words, %d distinct\n", total, nwords);
	for (int i = 0; i < nwords && i < 10; i++)
		printf("%6d  %s\n", all[i]->count, all[i]->word);
	return 0;
}
