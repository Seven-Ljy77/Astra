/*
 * 来源: 本项目原创，拓展二（shell）、拓展四、拓展七、拓展十一（作业控制）。GPL v2。
 * 参考: 作业控制的行为参照 bash。
 */
/*
 * sh: Astra的简易shell (拓展)
 * 支持:
 *   - 命令 + 参数; 不含'/'的命令名依次在 /bin、/sbin、/usr/bin、/test 中查找 (相当于PATH)
 *   - 引号: '...' 里的字符全部照原样; "..." 里和引号外 \ 取消下一个字符的特殊含义; 没有变量, 不做其他替换
 *   - 管道 a | b | c
 *   - 条件执行 a && b: 前一条(可以是管道)退出码为0才执行后一条; 不能和 & 写在同一行
 *   - 重定向 < file, > file (覆盖), >> file (追加)
 *   - 行编辑: 方向键、历史(上下键)、Tab补全 (控制台原始模式, 由shell自己处理, 见下面的行编辑器)
 *   - 后台任务: 命令行以 & 结尾时不等待它结束; 每次显示提示符前报告已经结束的后台任务
 *   - 内置命令 cd、pwd、exit、jobs、fg、bg; 提示符显示当前工作目录; clear是独立的用户程序
 *   - Ctrl-C中断前台任务: 每个命令行(包括管道的各阶段)放进一个新的进程组, 前台任务运行期间
 *     把控制台的前台进程组设为它, Ctrl-C的SIGINT只发给这个组; shell自己忽略SIGINT, 后台任务不在前台组里
 *   - 作业控制 (Astra拓展十一): Ctrl-Z让前台任务停止(SIGTSTP), 它进入任务表; fg把任务放回前台并让它继续,
 *     bg让它在后台继续; 后台任务读控制台时被SIGTTIN停止; jobs显示Running/Stopped, +表示当前任务
 *   - 从标准输入逐行读取命令 (Ctrl-D退出)
 *   - sh < script (标准输入是文件) 或 sh -s: 批量执行, 也供程序使用 (astracode的run_command): 不显示提示符、不改动终端的模式和
 *     前台进程组, 所有命令留在调用者安排的进程组里, 退出码是最后一条命令的退出码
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
static int background;      // 这一行以 & 结尾 (parse设置)

/*
	任务表: 一个任务就是一条命令行(可能是多个阶段的管道), 以&结尾启动的, 或者在前台被Ctrl-Z停止的
	任务编号是 槽位下标+1, 和bash一样优先使用最小的空闲编号
	所有阶段都被回收后, 任务才算结束
*/
#define MAX_JOBS 8
#define JOB_TEXT 64
typedef struct job {
	int used;
	int pids[MAX_STAGE];    // 各阶段的pid, 回收后置0
	int npid;
	int left;               // 还没有回收的阶段数
	int status;             // 最后一个阶段的退出码 (管道的退出码以最后一个阶段为准)
	int pgid;               // 进程组 (= 第一个阶段的pid), fg/bg向整个组发SIGCONT
	int stopped;            // 被停止了 (作业控制)
	char text[JOB_TEXT];    // 命令行原文 (显示用)
} job_t;
static job_t jobs[MAX_JOBS];
static int cur_job = -1;          // 当前任务 (jobs中标+, fg/bg不带参数时的对象): 最近一个被停止或放到后台的
static char line_text[JOB_TEXT];  // 正在执行的命令的原文 (save_text设置)
static void reap_jobs(int notify);
static int script;                // sh -s: 由程序启动, 不与终端交互
static int shell_pgid;            // shell自己的进程组 (前台任务结束后把前台交还给它)

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/*
 * ---------------- 行编辑器 ----------------
 * 控制台切换到原始模式后, 内核不再回显和编辑, 所有按键以字节的形式交给shell, 编辑完全在这里完成:
 *   左右/Home/End/Delete 移动与删除, 行内插入, Ctrl-A/E/U/K, Ctrl-C 放弃本行, Ctrl-D 空行退出,
 *   上下键浏览历史, Tab 补全命令名和文件名
 * 每次修改都整行重绘: "\r" + 提示符 + 内容 + 清除行尾 + 把光标移回编辑位置 (不处理超过终端宽度的长行)
 */
#define HIST_MAX 32

static char hist[HIST_MAX][LINE_MAX];
static int nhist;
static char prompt[MAXLEN_STR + 8];
static int len, pos;           // 当前行长度与光标位置
static char saved[LINE_MAX];   // 浏览历史时暂存正在输入的内容

static void refresh(void)
{
	line[len] = '\0';
	fprintf(STDOUT, "\r%s%s\033[K", prompt, line);
	if (len > pos)
		fprintf(STDOUT, "\033[%dD", len - pos);
}

static void insert(char c)
{
	if (len >= LINE_MAX - 1)
		return;
	for (int i = len; i > pos; i--)
		line[i] = line[i - 1];
	line[pos++] = c;
	len++;
}

static void insert_str(char *s)
{
	for (; *s; s++)
		insert(*s);
}

static void erase(int from, int to) // 删除[from, to)
{
	int n = to - from;
	for (int i = to; i <= len; i++)
		line[i - n] = line[i];
	len -= n;
	pos = from;
}

static void load_line(char *s)
{
	strcpy(line, s);
	len = pos = strlen(s);
}

static void history_add(void)
{
	line[len] = '\0';
	if (len == 0 || (nhist > 0 && strcmp(hist[nhist - 1], line) == 0))
		return;
	if (nhist == HIST_MAX) {
		for (int i = 1; i < HIST_MAX; i++)
			strcpy(hist[i - 1], hist[i]);
		nhist--;
	}
	strcpy(hist[nhist++], line);
}

/* ---- Tab补全 ---- */

static char matches[32][MAXLEN_FILENAME];
static int nmatch;

/* 命令搜索路径 (相当于PATH=/bin:/sbin:/usr/bin:/test): 基本命令、系统管理、应用程序、测试程序 */
static char *path_dirs[] = {"/bin", "/sbin", "/usr/bin", "/test"};
#define NPATH ((int)(sizeof(path_dirs) / sizeof(path_dirs[0])))

/* dir目录下的name是不是目录 */
static int is_directory(char *dir, char *name)
{
	char full[MAXLEN_STR + 1];
	int dl = strlen(dir);
	if (dl + 1 + strlen(name) > MAXLEN_STR)
		return 0;
	strcpy(full, dir);
	if (dl > 0 && full[dl - 1] != '/')
		full[dl++] = '/';
	strcpy(full + dl, name);
	uint32 fd = sys_open(full, OPEN_READ);
	if (fd == (uint32)-1)
		return 0;
	file_stat_t st;
	int res = sys_fstat(fd, &st) != (uint32)-1 && st.type == TYPE_DIR;
	sys_close(fd);
	return res;
}

/* 把目录dir中以base开头的名字追加到matches[] (调用者负责清零nmatch, 重名只保留一个)
   skip_dir: 不要目录, 用于补全命令名 (/test下有存放测试文件的子目录) */
static void collect(char *dir, char *base, int skip_dir)
{
	uint32 fd = sys_open(dir, OPEN_READ);
	if (fd == (uint32)-1)
		return;
	/* 目录可能很大: 按它的大小临时向堆申请缓冲区, 用完归还 */
	file_stat_t st;
	uint64 heap = sys_brk(0);
	if (sys_fstat(fd, &st) == (uint32)-1 || st.type != TYPE_DIR || sys_brk(heap + st.size) == (uint64)-1) {
		sys_close(fd);
		return;
	}
	dentry_t *de = (dentry_t *)heap;
	uint32 bytes = sys_get_dentries(fd, de, st.size);
	sys_close(fd);
	int bl = strlen(base);
	for (uint32 i = 0; i < bytes / sizeof(dentry_t) && nmatch < 32; i++) {
		char *name = de[i].name;
		if (strncmp(name, base, bl) != 0)
			continue;
		if (name[0] == '.' && base[0] != '.')
			continue; // 不补全 . 和 ..
		if (skip_dir && is_directory(dir, name))
			continue;
		int dup = 0;
		for (int k = 0; k < nmatch; k++)
			if (strcmp(matches[k], name) == 0)
				dup = 1;
		if (!dup)
			strcpy(matches[nmatch++], name);
	}
	sys_brk(heap);
}

static void complete(void)
{
	int ws = pos;
	while (ws > 0 && !is_space(line[ws - 1]) && line[ws - 1] != '|' && line[ws - 1] != '<' && line[ws - 1] != '>' && line[ws - 1] != '&')
		ws--;
	char word[MAXLEN_STR + 1];
	if (pos - ws > MAXLEN_STR)
		return;
	for (int i = ws; i < pos; i++)
		word[i - ws] = line[i];
	word[pos - ws] = '\0';

	/* 这个词是不是命令 (它前面没有其他词, 或者前面是 | 或 &&) */
	int k = ws;
	while (k > 0 && is_space(line[k - 1]))
		k--;
	int is_cmd = (k == 0 || line[k - 1] == '|' || (k >= 2 && line[k - 1] == '&' && line[k - 2] == '&'));

	char dir[MAXLEN_STR + 1];
	char *base = word;
	char *slash = NULL;
	for (char *p = word; *p; p++)
		if (*p == '/')
			slash = p;
	if (slash != NULL) {
		int dl = slash - word;
		if (dl == 0) {
			strcpy(dir, "/");
		} else {
			for (int i = 0; i < dl; i++)
				dir[i] = word[i];
			dir[dl] = '\0';
		}
		base = slash + 1;
	} else
		strcpy(dir, ".");

	nmatch = 0;
	int search_path = is_cmd && slash == NULL; // 命令名: 在搜索路径的各个目录里找
	if (search_path) {
		for (int i = 0; i < NPATH; i++)
			collect(path_dirs[i], base, 1);
	} else
		collect(dir, base, 0);
	if (nmatch == 0)
		return;

	/* 公共前缀 */
	char common[MAXLEN_FILENAME];
	strcpy(common, matches[0]);
	int cl = strlen(common);
	for (int i = 1; i < nmatch; i++) {
		int j = 0;
		while (j < cl && matches[i][j] == common[j])
			j++;
		cl = j;
	}
	common[cl] = '\0';
	int bl = strlen(base);

	if (nmatch == 1 && search_path) {
		insert_str(common + bl);
		insert(' '); // 命令名补全后加空格
	} else if (nmatch == 1) {
		insert_str(common + bl);
		/* 目录补一个'/', 其他补一个空格 */
		insert(is_directory(dir, common) ? '/' : ' ');
	} else if (cl > bl) {
		insert_str(common + bl);
	} else {
		/* 没有更多公共前缀: 列出所有候选, 再重绘当前行 */
		fprintf(STDOUT, "\r\n");
		for (int i = 0; i < nmatch; i++)
			fprintf(STDOUT, "%s  ", matches[i]);
		fprintf(STDOUT, "\r\n");
	}
}

/* 读一个字节, EOF返回-1 (一次只读一个字节, 提前敲下的字符留在内核缓冲区里给后面的程序) */
static int getch(void)
{
	char c;
	return sys_read(STDIN, 1, &c) == 1 ? (uint8)c : -1;
}

/* 读一行: 返回0表示EOF。编辑期间控制台处于原始模式, 返回前恢复行模式, 这样被启动的程序行为不变 */
static int read_line(void)
{
	int hidx;
	len = pos = 0;
	line[0] = '\0';
	hidx = nhist;
	sys_consmode(1);
	fprintf(STDOUT, "%s", prompt);

	for (;;) {
		int c = getch();
		if (c < 0) { // 输入已经结束 (例如sh < script)
			sys_consmode(0);
			return len > 0;
		}
		if (c == '\n') {
			fprintf(STDOUT, "\r\n");
			break;
		} else if (c == 4) { // Ctrl-D: 空行时是EOF, 否则删除光标处字符
			if (len == 0) {
				sys_consmode(0);
				return 0;
			}
			if (pos < len)
				erase(pos, pos + 1);
		} else if (c == 3) { // Ctrl-C: 放弃本行
			fprintf(STDOUT, "^C\r\n");
			len = pos = 0;
			break;
		} else if (c == 1) {
			pos = 0;
		} else if (c == 5) {
			pos = len;
		} else if (c == 21) { // Ctrl-U: 删除光标前的内容
			erase(0, pos);
		} else if (c == 11) { // Ctrl-K: 删除光标后的内容
			erase(pos, len);
		} else if (c == 127 || c == 8) {
			if (pos > 0)
				erase(pos - 1, pos);
		} else if (c == '\t') {
			complete();
		} else if (c == 27) { // 转义序列: ESC [ ...
			// 序列的后续字节会紧跟着到来; 等1个滴答还没有, 说明是单独按下的Esc, 忽略它
			if (sys_cons_wait(1) == 0)
				continue;
			if (getch() != '[')
				continue;
			int d = getch();
			if (d == 'A') { // 上: 更早的历史
				if (hidx > 0) {
					if (hidx == nhist) {
						line[len] = '\0';
						strcpy(saved, line);
					}
					load_line(hist[--hidx]);
				}
			} else if (d == 'B') { // 下: 更新的历史, 最后回到正在输入的内容
				if (hidx < nhist) {
					hidx++;
					load_line(hidx == nhist ? saved : hist[hidx]);
				}
			} else if (d == 'C') {
				if (pos < len)
					pos++;
			} else if (d == 'D') {
				if (pos > 0)
					pos--;
			} else if (d == 'H') {
				pos = 0;
			} else if (d == 'F') {
				pos = len;
			} else if (d >= '0' && d <= '9') { // ESC [ n ~
				int e = getch();
				if (e == '~') {
					if (d == '3' && pos < len)
						erase(pos, pos + 1);
					else if (d == '1' || d == '7')
						pos = 0;
					else if (d == '4' || d == '8')
						pos = len;
				}
			}
		} else if (c >= 32 && c < 127) {
			insert((char)c);
		}
		refresh();
	}

	line[len] = '\0';
	history_add();
	sys_consmode(0);
	return 1;
}

/* sh -s: 读一行, 不回显也不解释控制字符; 返回0表示结束 */
static int read_script_line(void)
{
	int c;
	len = 0;
	while ((c = getch()) >= 0 && c != '\n') {
		if (len == LINE_MAX - 1) { // 执行截断的命令很危险, 直接放弃
			fprintf(STDERR, "sh: line too long (at most %d bytes)\n", LINE_MAX - 1);
			sys_exit(2);
		}
		line[len++] = (char)c;
	}
	line[len] = '\0';
	return c >= 0 || len > 0;
}

/* 去掉引号后的各个单词存放在这里 (一个单词最多比原文多一个结尾的\0); 不修改命令行本身 */
static char words[LINE_MAX * 2];

/* 取一个单词写到*out处, 返回单词之后的位置; 引号没有配对时返回NULL */
static char *get_word(char *p, char **out)
{
	char *w = *out;
	for (; *p && !is_space(*p) && *p != '|' && *p != '<' && *p != '>' && *p != '&'; p++) {
		if (*p == '\'' || *p == '"') {
			char q = *p++;
			for (; *p != q; p++) {
				if (q == '"' && *p == '\\' && (p[1] == '"' || p[1] == '\\'))
					p++;
				if (*p == '\0')
					return NULL;
				*w++ = *p;
			}
		} else {
			if (*p == '\\' && p[1])
				p++;
			*w++ = *p;
		}
	}
	*w++ = '\0';
	*out = w;
	return p;
}

/* 解析一条命令(可以是管道)到cmds, 返回阶段数, 语法错误返回-1 */
static int parse(char *p)
{
	int ncmd = 0;
	char *next_word = words;
	memset(&cmds[0], 0, sizeof(cmd_t));
	background = 0;

	while (1) {
		while (is_space(*p))
			p++;
		if (*p == '\0')
			break;
		cmd_t *c = &cmds[ncmd];

		if (*p == '&') { // & 只能出现在行尾
			p++;
			while (is_space(*p))
				p++;
			if (*p != '\0' || c->argc == 0)
				return -1;
			background = 1;
			break;
		}

		if (*p == '|') {
			if (c->argc == 0 || ncmd + 1 == MAX_STAGE)
				return -1;
			p++;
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

		char *word = next_word, *begin = p;
		p = get_word(p, &next_word);
		if (p == NULL || p == begin)
			return -1;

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
		uint32 fd = sys_open(c->out_file, OPEN_CREATE | OPEN_WRITE | (c->append ? OPEN_APPEND : OPEN_TRUNC));
		if (fd == (uint32)-1) {
			fprintf(STDERR, "sh: cannot create %s\n", c->out_file);
			sys_exit(1);
		}
		sys_dup2(fd, STDOUT);
		sys_close(fd);
	}

	char path[MAXLEN_STR + 1];
	char *name = c->argv[0];
	if (strchr(name, '/') != NULL) {
		sys_exec(name, c->argv);
	} else {
		/* 依次尝试 /bin/name、/sbin/name ……; exec成功就不会返回 */
		for (int i = 0; i < NPATH; i++) {
			int dl = strlen(path_dirs[i]);
			if (dl + 1 + strlen(name) > MAXLEN_STR)
				break;
			strcpy(path, path_dirs[i]);
			path[dl] = '/';
			strcpy(path + dl + 1, name);
			sys_exec(path, c->argv);
		}
	}
	fprintf(STDERR, "sh: %s: command not found\n", name);
	sys_exit(127);
}

static job_t *job_alloc(void)
{
	for (int j = 0; j < MAX_JOBS; j++)
		if (!jobs[j].used) {
			memset(&jobs[j], 0, sizeof(job_t));
			jobs[j].used = 1;
			return &jobs[j];
		}
	return NULL;
}

static void job_print(job_t *job, char *what)
{
	int id = (int)(job - jobs);
	fprintf(STDOUT, "[%d]%s  %s %s\n", id + 1, id == cur_job ? "+" : " ", what, job->text);
}

/* 任务结束: 释放槽位; 当前任务结束时, 改用编号最大的另一个任务 */
static void job_free(job_t *job)
{
	job->used = 0;
	if (cur_job == (int)(job - jobs)) {
		cur_job = -1;
		for (int j = MAX_JOBS - 1; j >= 0 && cur_job < 0; j--)
			if (jobs[j].used)
				cur_job = j;
	}
}

/*
	在前台等待一个任务 (各阶段的pid在job->pids中, 已经回收的为0)
	把控制台的前台进程组交给它, Ctrl-C/Ctrl-Z只会发给它; 逐个等待各阶段 (只等指定的pid, 不会误收别的任务)
	WAIT_UNTRACED: 有一个阶段被停止(Ctrl-Z), 整个任务就算停止 (Ctrl-Z发给了整个组, 其余阶段也会停止)
	返回1表示任务被停止, 0表示全部结束; 结束后把前台交还给shell
*/
static int wait_fg(job_t *job)
{
	int stopped = 0;
	if (!script)
		sys_tcsetpgrp(job->pgid);
	for (int i = 0; i < job->npid && !stopped; i++) {
		if (job->pids[i] == 0)
			continue;
		uint32 status = 0;
		int r = sys_waitpid(job->pids[i], &status, WAIT_UNTRACED);
		if (r == job->pids[i] && WIFSTOPPED(status)) {
			stopped = 1;
			break;
		}
		job->pids[i] = 0;
		job->left--;
		if (i == job->npid - 1)
			job->status = (int)status;
	}
	if (!script)
		sys_tcsetpgrp(shell_pgid);
	job->stopped = stopped;
	return stopped;
}

/* 前台任务结束后的报告: 和bash一样, 被Ctrl-C打断时内核已经回显了^C, 不再多说; 被kill的报告一下 */
static void report_fg_end(int status)
{
	if (status == 128 + SIGKILL)
		fprintf(STDOUT, "Killed\n");
	else if (status == 128 + SIGTERM)
		fprintf(STDOUT, "Terminated\n");
	else if (status == 128 + SIGHUP)
		fprintf(STDOUT, "Hangup\n");
}

/* fg/bg的参数: 没有参数是当前任务, 否则是 %n 或 n; 找不到返回NULL */
static job_t *job_arg(int argc, char **argv, char *cmd)
{
	int id = cur_job;
	if (argc >= 2) {
		char *s = argv[1];
		if (*s == '%')
			s++;
		id = atoi(s) - 1;
	}
	if (id < 0 || id >= MAX_JOBS || !jobs[id].used) {
		fprintf(STDERR, "sh: %s: no such job\n", cmd);
		return NULL;
	}
	return &jobs[id];
}

/* 任务被停止: 记为当前任务并报告 */
static void job_stopped(job_t *job)
{
	job->stopped = 1;
	cur_job = (int)(job - jobs);
	job_print(job, "Stopped   ");
}

static int exit_warned;  // 有被停止的任务时, 第一次exit只提醒

/* 执行parse好的一条命令, 返回它的退出码 (后台任务返回0; 被停止返回128+SIGTSTP, 所以后面的&&部分不再执行) */
static int run_line(int ncmd)
{
	/* 内置命令只在单条命令时生效 (cd必须改变shell自己的状态) */
	if (ncmd == 1) {
		char *a0 = cmds[0].argv[0];
		if (strcmp(a0, "cd") == 0) {
			/* 没有参数时回到用户的工作区 */
			if (sys_chdir(cmds[0].argc < 2 ? "/home" : cmds[0].argv[1]) == (uint32)-1) {
				fprintf(STDERR, "sh: cd failed\n");
				return 1;
			}
			return 0;
		}
		if (strcmp(a0, "pwd") == 0) {
			char buf[MAXLEN_STR + 1];
			if (sys_getcwd(buf, sizeof(buf)) < 0)
				return 1;
			fprintf(STDOUT, "%s\n", buf);
			return 0;
		}
		if (strcmp(a0, "exit") == 0) {
			/* 和bash一样提醒一次; 再exit时退出, 被停止的任务收到SIGHUP+SIGCONT后结束 (内核的孤儿进程规则) */
			for (int j = 0; j < MAX_JOBS && !exit_warned; j++)
				if (jobs[j].used && jobs[j].stopped) {
					fprintf(STDERR, "There are stopped jobs.\n");
					exit_warned = 1;
					return 1;
				}
			sys_exit(0);
		}
		if (strcmp(a0, "jobs") == 0) {
			reap_jobs(0); // 先回收已经结束的, 剩下的才是还在运行或者被停止的
			for (int j = 0; j < MAX_JOBS; j++)
				if (jobs[j].used)
					job_print(&jobs[j], jobs[j].stopped ? "Stopped   " : "Running   ");
			return 0;
		}
		if (strcmp(a0, "fg") == 0) {
			reap_jobs(1);
			job_t *job = job_arg(cmds[0].argc, cmds[0].argv, "fg");
			if (job == NULL)
				return 1;
			fprintf(STDOUT, "%s\n", job->text);
			/* 先把前台交给它再让它继续: 它继续以后马上读控制台, 也不会被当成后台进程 */
			sys_tcsetpgrp(job->pgid);
			sys_kill(-job->pgid, SIGCONT);
			if (wait_fg(job)) {
				job_stopped(job);
				return 128 + SIGTSTP;
			}
			int status = job->status;
			report_fg_end(status);
			job_free(job);
			return status;
		}
		if (strcmp(a0, "bg") == 0) {
			reap_jobs(1);
			job_t *job = job_arg(cmds[0].argc, cmds[0].argv, "bg");
			if (job == NULL)
				return 1;
			if (!job->stopped) {
				fprintf(STDERR, "sh: bg: job %d is already running\n", (int)(job - jobs) + 1);
				return 1;
			}
			job->stopped = 0;
			cur_job = (int)(job - jobs);
			sys_kill(-job->pgid, SIGCONT);
			fprintf(STDOUT, "[%d]+ %s &\n", cur_job + 1, job->text);
			return 0;
		}
	}
	exit_warned = 0;

	job_t *job = NULL;
	if (background) {
		job = job_alloc();
		if (job == NULL) {
			fprintf(STDERR, "sh: too many background jobs\n");
			return 1;
		}
	}

	int pids[MAX_STAGE];
	uint32 prev_read = (uint32)-1; // 上一阶段管道的读端
	int started = 0;
	int pgid = 0;                  // 这一行命令的进程组号 = 第一个阶段的pid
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
			/*
				加入这一行命令的进程组 (第一个阶段新建组); 父进程也会对它调用一次setpgid,
				谁先运行都一样, 保证exec之前已经在组里
				shell忽略SIGINT、SIGTSTP、SIGTTIN, 而忽略会被fork和exec继承, 所以子进程要恢复默认动作,
				否则Ctrl-C中断不了它、Ctrl-Z停不下它
			*/
			if (!script)
				sys_setpgid(0, pgid);
			signal(SIGINT, SIG_DFL);
			if (!script) // 没有人能恢复被停止的命令, 保持调用者的设置
				signal(SIGTSTP, SIG_DFL);
			signal(SIGTTIN, SIG_DFL);
			/* 后台任务不能和shell抢键盘输入: 第一个阶段的标准输入改为/dev/null */
			if (background && i == 0 && cmds[0].in_file == NULL) {
				uint32 fd = sys_open("/dev/null", OPEN_READ);
				if (fd != (uint32)-1) {
					sys_dup2(fd, STDIN);
					sys_close(fd);
				}
			}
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
		pids[started++] = (int)pid;
		if (pgid == 0)
			pgid = (int)pid;
		if (!script)
			sys_setpgid((int)pid, pgid);
		/* 父进程: 关掉不再需要的管道端, 否则读者永远等不到EOF */
		if (prev_read != (uint32)-1)
			sys_close(prev_read);
		if (fds[1] != (uint32)-1)
			sys_close(fds[1]);
		prev_read = fds[0];
	}
	if (prev_read != (uint32)-1)
		sys_close(prev_read);

	if (started == 0) {
		if (job != NULL)
			job_free(job);
		return 1;
	}

	job_t fg_job;              // 前台任务先放在这里, 被Ctrl-Z停止时才进入任务表
	if (job == NULL) {
		memset(&fg_job, 0, sizeof(fg_job));
		job = &fg_job;
	}
	for (int i = 0; i < started; i++)
		job->pids[i] = pids[i];
	job->npid = job->left = started;
	job->pgid = pgid;
	strcpy(job->text, line_text);

	if (job != &fg_job) { // 后台: 已经登记在任务表里, 不等待
		cur_job = (int)(job - jobs);
		fprintf(STDOUT, "[%d] %d\n", cur_job + 1, pids[started - 1]);
		return 0;
	}

	if (!wait_fg(job)) {
		report_fg_end(job->status);
		return started < ncmd ? 1 : job->status; /* 有阶段没能启动也算失败 */
	}
	/* 被Ctrl-Z停止: 登记到任务表 */
	job_t *slot = job_alloc();
	if (slot == NULL) { /* 任务表满了, 没法管理它: 让它继续并在前台等它结束 */
		fprintf(STDERR, "sh: too many jobs, continuing it\n");
		sys_tcsetpgrp(pgid);
		sys_kill(-pgid, SIGCONT);
		while (wait_fg(job))
			sys_kill(-pgid, SIGCONT);
		return job->status;
	}
	memmove(slot, job, sizeof(job_t));
	slot->used = 1;
	job_stopped(slot);
	return 128 + SIGTSTP;
}

/* 后台任务结束时的状态文字 */
static void print_job_end(int id, int status, char *text)
{
	char *what = NULL;
	if (status == 0)
		what = "Done      ";
	else if (status == 128 + SIGINT)
		what = "Interrupt ";
	else if (status == 128 + SIGKILL)
		what = "Killed    ";
	else if (status == 128 + SIGTERM)
		what = "Terminated";
	else if (status == 128 + SIGHUP)
		what = "Hangup    ";
	else if (status == -1)
		what = "Fault     "; /* 非法访问等异常, 被内核终止 */
	if (what != NULL)
		fprintf(STDOUT, "[%d]  %s %s\n", id, what, text);
	else
		fprintf(STDOUT, "[%d]  Exit %d    %s\n", id, status, text);
}

/*
	不阻塞地回收已经结束的后台进程; 整个任务结束时报告一次
	WAIT_UNTRACED: 后台任务被停止(读控制台收到SIGTTIN, 或者被kill -STOP)时也报告, 标记为Stopped
	notify为0时不报告停止 (jobs紧接着会列出它, 不必说两遍)
*/
static void reap_jobs(int notify)
{
	uint32 status;
	int pid;
	while ((pid = sys_waitpid(-1, &status, WAIT_NOHANG | WAIT_UNTRACED)) > 0) {
		for (int j = 0; j < MAX_JOBS; j++) {
			job_t *job = &jobs[j];
			if (!job->used)
				continue;
			for (int i = 0; i < job->npid; i++) {
				if (job->pids[i] != pid)
					continue;
				if (WIFSTOPPED(status)) {
					if (!job->stopped) {
						job->stopped = 1;
						cur_job = j;
						if (notify)
							job_print(job, "Stopped   ");
					}
					continue;
				}
				job->pids[i] = 0;
				job->left--;
				if (i == job->npid - 1)
					job->status = (int)status;
			}
			if (job->used && job->left == 0) {
				print_job_end(j + 1, job->status, job->text);
				job_free(job);
			}
		}
	}
}

/* 从p开始找下一个&&, 跳过引号里的; 找不到返回NULL */
static char *find_and(char *p)
{
	char q = 0; // 当前在哪种引号里
	for (; p[0] && p[1]; p++) {
		if (p[0] == '\\' && q != '\'')
			p++;
		else if (q ? p[0] == q : p[0] == '\'' || p[0] == '"')
			q = q ? 0 : p[0];
		else if (!q && p[0] == '&' && p[1] == '&')
			return p;
	}
	return NULL;
}

/* 保存命令原文 (去掉两端的空白和行尾的&), 任务列表显示用 */
static void save_text(char *p)
{
	while (is_space(*p))
		p++;
	int n = 0;
	for (; p[n] && n < JOB_TEXT - 1; n++)
		line_text[n] = p[n];
	while (n > 0 && (is_space(line_text[n - 1]) || line_text[n - 1] == '&'))
		n--;
	line_text[n] = '\0';
}

/*
	执行一行: 用&&分开的若干条命令, 前一条成功才执行下一条
	先把每一条都解析一遍, 有语法错误时整行都不执行 (和bash一样)
*/
static int run_input(void)
{
	char *seg = line;
	int nseg = 0, bg = 0, status = 0;
	while (1) {
		char *op = find_and(seg);
		if (op != NULL)
			*op = '\0';
		int n = parse(seg);
		if (op != NULL)
			*op = '&';
		bg |= n > 0 && background;
		/* 空行可以; &&两边必须都有命令; 整条&&链放到后台需要子shell, 没有实现 */
		if (n < 0 || (n == 0 && (nseg > 0 || op != NULL)) || (bg && (nseg > 0 || op != NULL))) {
			fprintf(STDERR, "sh: syntax error\n");
			return 2;
		}
		nseg++;
		if (op == NULL)
			break;
		seg = op + 2;
	}

	seg = line;
	for (int i = 0; i < nseg; i++) {
		char *op = find_and(seg);
		if (op != NULL)
			*op = '\0';
		save_text(seg);
		int n = parse(seg);
		if (n == 0 || (status = run_line(n)) != 0)
			break;
		if (op != NULL)
			seg = op + 2;
	}
	return status;
}

void main(int argc, char *argv[])
{
	file_stat_t st;
	if ((argc > 1 && strcmp(argv[1], "-s") == 0) || (sys_fstat(STDIN, &st) == 0 && st.type == TYPE_DATA)) {
		int status = 0;
		script = 1;
		while (read_script_line())
			status = run_input();
		sys_exit(status);
	}
	/* shell自成一个进程组并占据控制台前台; 自己忽略Ctrl-C (读命令行时Ctrl-C由行编辑器处理) */
	signal(SIGINT, SIG_IGN);
	/* 作业控制: shell自己不能被Ctrl-Z或者SIGTTIN停住 (和bash一样), 子进程在exec之前恢复默认动作 */
	signal(SIGTSTP, SIG_IGN);
	signal(SIGTTIN, SIG_IGN);
	sys_setpgid(0, 0);
	shell_pgid = (int)sys_getpid();
	sys_tcsetpgrp(shell_pgid);

	while (1) {
		reap_jobs(1);
		/* 提示符: 当前工作目录 + " $ " (每次重新查询, cd之后立即生效) */
		if (sys_getcwd(prompt, MAXLEN_STR + 1) < 0)
			strcpy(prompt, "?");
		strcpy(prompt + strlen(prompt), " $ ");
		if (!read_line())
			break;
		run_input();
	}
	fprintf(STDOUT, "\n");
	sys_exit(0);
}
