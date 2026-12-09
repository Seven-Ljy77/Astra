/*
 * sh: Astra的简易shell (拓展)
 * 支持:
 *   - 命令 + 参数; 不含'/'的命令名在根目录下查找 (所有用户程序都放在根目录)
 *   - 管道 a | b | c
 *   - 重定向 < file, > file (覆盖), >> file (追加)
 *   - 内置命令 cd、pwd、exit; 提示符显示当前工作目录; clear是独立的用户程序
 *   - 从标准输入逐行读取命令 (Ctrl-D退出), 所以也可以用 sh < script 批量执行
 */
#include "help.h"

#define MAX_STAGE 8
#define MAX_ARGS  16
#define LINE_MAX  256

typedef struct cmd {
	char *argv[MAX_ARGS + 1];
	int argc;
	char *in_file;       // < 重定向
	char *out_file;      // > 或 >> 重定向
	int append;
} cmd_t;

static char line[LINE_MAX];
static cmd_t cmds[MAX_STAGE];

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* 读一行: 返回0表示EOF; 一次read一个字节, 避免多读走后续程序要用的输入 */
static int read_line(void)
{
	int n = 0;
	char c = 0;
	while (n < LINE_MAX - 1) {
		if (sys_read(STDIN, 1, &c) != 1)
			break;
		if (c == '\n')
			break;
		line[n++] = c;
	}
	line[n] = '\0';
	return n > 0 || c == '\n';
}

/* 解析一行命令到cmds, 返回阶段数, 语法错误返回-1; 原地修改line, 把单词切开 */
static int parse(void)
{
	int ncmd = 0;
	char *p = line;
	memset(&cmds[0], 0, sizeof(cmd_t));

	while (1) {
		while (is_space(*p))
			p++;
		if (*p == '\0')
			break;
		cmd_t *c = &cmds[ncmd];

		if (*p == '|') {
			if (c->argc == 0 || ncmd + 1 == MAX_STAGE)
				return -1;
			*p++ = '\0';
			ncmd++;
			memset(&cmds[ncmd], 0, sizeof(cmd_t));
			continue;
		}

		char **target = NULL;
		if (*p == '<') {
			p++;
			target = &c->in_file;
		} else if (*p == '>') {
			p++;
			if (*p == '>') {
				p++;
				c->append = 1;
			}
			target = &c->out_file;
		}
		if (target != NULL) {
			while (is_space(*p))
				p++;
		}

		char *word = p;
		while (*p && !is_space(*p) && *p != '|' && *p != '<' && *p != '>')
			p++;
		if (word == p)
			return -1;
		char *end = p;
		if (is_space(*p))
			p++;
		*end = '\0';

		if (target != NULL)
			*target = word;
		else {
			if (c->argc == MAX_ARGS)
				return -1;
			c->argv[c->argc++] = word;
		}
	}

	if (cmds[ncmd].argc == 0)
		return ncmd == 0 && cmds[0].in_file == NULL && cmds[0].out_file == NULL ? 0 : -1;
	return ncmd + 1;
}

/* 在子进程里应用重定向并执行命令 */
static void run_child(cmd_t *c)
{
	if (c->in_file != NULL) {
		uint32 fd = sys_open(c->in_file, OPEN_READ);
		if (fd == (uint32)-1) {
			fprintf(STDERR, "sh: cannot open %s\n", c->in_file);
			sys_exit(1);
		}
		sys_dup2(fd, STDIN);
		sys_close(fd);
	}
	if (c->out_file != NULL) {
		if (!c->append)
			sys_unlink(c->out_file); // 没有O_TRUNC: 先删除再创建, 达到覆盖的效果
		uint32 fd = sys_open(c->out_file, OPEN_CREATE | OPEN_WRITE);
		if (fd == (uint32)-1) {
			fprintf(STDERR, "sh: cannot create %s\n", c->out_file);
			sys_exit(1);
		}
		if (c->append) { // 追加: 定位到文件末尾
			file_stat_t st;
			if (sys_fstat(fd, &st) != (uint32)-1)
				sys_lseek(fd, st.size, LSEEK_SET);
		}
		sys_dup2(fd, STDOUT);
		sys_close(fd);
	}

	char path[MAXLEN_STR + 1];
	char *name = c->argv[0];
	if (strchr(name, '/') != NULL) {
		sys_exec(name, c->argv);
	} else {
		path[0] = '/';
		strcpy(path + 1, name);
		sys_exec(path, c->argv);
	}
	fprintf(STDERR, "sh: %s: command not found\n", name);
	sys_exit(127);
}

static void run_line(int ncmd)
{
	/* 内置命令只在单条命令时生效 (cd必须改变shell自己的状态) */
	if (ncmd == 1) {
		char *a0 = cmds[0].argv[0];
		if (strcmp(a0, "cd") == 0) {
			if (cmds[0].argc < 2 || sys_chdir(cmds[0].argv[1]) == (uint32)-1)
				fprintf(STDERR, "sh: cd failed\n");
			return;
		}
		if (strcmp(a0, "pwd") == 0) {
			char buf[MAXLEN_STR + 1];
			if (sys_getcwd(buf, sizeof(buf)) >= 0)
				fprintf(STDOUT, "%s\n", buf);
			return;
		}
		if (strcmp(a0, "exit") == 0)
			sys_exit(0);
	}

	uint32 prev_read = (uint32)-1; // 上一阶段管道的读端
	int started = 0;
	for (int i = 0; i < ncmd; i++) {
		uint32 fds[2] = {(uint32)-1, (uint32)-1};
		if (i + 1 < ncmd && sys_pipe(fds) == (uint32)-1) {
			fprintf(STDERR, "sh: pipe failed\n");
			break;
		}
		uint32 pid = sys_fork();
		if (pid == (uint32)-1) {
			fprintf(STDERR, "sh: fork failed\n");
			if (fds[0] != (uint32)-1) {
				sys_close(fds[0]);
				sys_close(fds[1]);
			}
			break;
		}
		if (pid == 0) {
			if (prev_read != (uint32)-1) {
				sys_dup2(prev_read, STDIN);
				sys_close(prev_read);
			}
			if (fds[1] != (uint32)-1) {
				sys_dup2(fds[1], STDOUT);
				sys_close(fds[0]);
				sys_close(fds[1]);
			}
			run_child(&cmds[i]);
		}
		started++;
		/* 父进程: 关掉不再需要的管道端, 否则读者永远等不到EOF */
		if (prev_read != (uint32)-1)
			sys_close(prev_read);
		if (fds[1] != (uint32)-1)
			sys_close(fds[1]);
		prev_read = fds[0];
	}
	if (prev_read != (uint32)-1)
		sys_close(prev_read);

	uint32 status;
	for (int i = 0; i < started; i++)
		sys_wait(&status);
}

void main(int argc, char *argv[])
{
	while (1) {
		/* 提示符: 当前工作目录 + "$ " (目录由每个命令执行后重新查询, cd之后立即生效) */
		char cwd[MAXLEN_STR + 1];
		if (sys_getcwd(cwd, sizeof(cwd)) < 0)
			strcpy(cwd, "?");
		fprintf(STDOUT, "%s $ ", cwd);
		if (!read_line())
			break;
		int n = parse();
		if (n < 0)
			fprintf(STDERR, "sh: syntax error\n");
		else if (n > 0)
			run_line(n);
	}
	fprintf(STDOUT, "\n");
	sys_exit(0);
}
