/*
 * calc.c: 整数计算器 —— 用递归下降法解析表达式
 * 支持 + - * / % ( )、一元负号、变量 (a ~ z) 赋值 如 x = 3 * 4
 * 用法: gcc /home/demo/calc.c -o calc && ./calc     然后逐行输入表达式, 输入 quit 或 Ctrl-D 结束
 *
 * 文法:
 *   line   = ident "=" expr | expr
 *   expr   = term (("+" | "-") term)*
 *   term   = unary (("*" | "/" | "%") unary)*
 *   unary  = "-" unary | primary
 *   primary = number | ident | "(" expr ")"
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char *p;      /* 当前读到的位置 */
static const char *err;    /* 出错信息 (第一次出错时设置) */
static const char *err_at; /* 出错的位置 */
static long vars[26];

static void skip_space(void)
{
	while (isspace(*p))
		p++;
}

static void fail(const char *msg)
{
	if (!err) {
		err = msg;
		err_at = p;
	}
}

static long expr(void);

static long primary(void)
{
	skip_space();
	if (*p == '(') {
		p++;
		long v = expr();
		skip_space();
		if (*p != ')')
			fail("expected ')'");
		else
			p++;
		return v;
	}
	if (isdigit(*p)) {
		long v = 0;
		while (isdigit(*p))
			v = v * 10 + (*p++ - '0');
		return v;
	}
	if (islower(*p))
		return vars[*p++ - 'a'];
	fail("expected a number, a variable or '('");
	return 0;
}

static long unary(void)
{
	skip_space();
	if (*p == '-') {
		p++;
		return -unary();
	}
	return primary();
}

static long term(void)
{
	long v = unary();
	for (;;) {
		skip_space();
		char op = *p;
		if (op != '*' && op != '/' && op != '%')
			return v;
		p++;
		long r = unary();
		if (op == '*') {
			v *= r;
		} else if (r == 0) {
			fail("division by zero");
			return 0;
		} else {
			v = op == '/' ? v / r : v % r;
		}
	}
}

static long expr(void)
{
	long v = term();
	for (;;) {
		skip_space();
		if (*p == '+') {
			p++;
			v += term();
		} else if (*p == '-') {
			p++;
			v -= term();
		} else {
			return v;
		}
	}
}

/* 计算一行, 成功返回1 */
static int eval_line(const char *line, long *result)
{
	p = line;
	err = NULL;
	skip_space();
	int target = -1;
	/* 形如 "x = ..." 的赋值 */
	if (islower(p[0])) {
		const char *q = p + 1;
		while (*q == ' ')
			q++;
		if (*q == '=') {
			target = p[0] - 'a';
			p = q + 1;
		}
	}
	long v = expr();
	skip_space();
	if (*p && !err)
		fail("unexpected character");
	if (err)
		return 0;
	if (target >= 0)
		vars[target] = v;
	*result = v;
	return 1;
}

int main(void)
{
	char line[256];
	printf("integer calculator: + - * / %% ( ), variables a-z (x = 1 + 2); 'quit' to exit\n");
	for (;;) {
		printf("> ");
		if (!fgets(line, sizeof(line), stdin))
			break;
		line[strcspn(line, "\n")] = 0;
		if (strcmp(line, "quit") == 0)
			break;
		if (line[0] == 0)
			continue;
		long v;
		if (eval_line(line, &v))
			printf("%ld\n", v);
		else
			printf("error: %s at column %d\n", err, (int)(err_at - line) + 1);
	}
	printf("\n");
	return 0;
}
