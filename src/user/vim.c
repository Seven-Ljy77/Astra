/*
 * 来源: 本项目原创，拓展二（类 vim 编辑器）。GPL v2。
 * 参考: 按键与模式参照 vim 的行为，终端控制使用 ANSI/VT100 转义序列。
 */
/*
 * vim: 类vim的简易全屏文本编辑器 (Astra拓展)
 *
 * 用法: vim 文件名  (文件不存在时保存后创建)
 * 三种模式:
 *   普通模式  h j k l / 方向键 移动, 0 $ 行首行尾, gg G 文件首尾, x 删除字符,
 *             dd 删除(剪切)一行, yy 复制一行, p P 在下方/上方粘贴,
 *             i a I A o O 进入插入模式, : 进入命令行
 *   插入模式  输入文字, 回车换行, 退格删除(行首退格合并到上一行), 方向键/Home/End/Delete, Esc 回到普通模式
 *   命令行    :w [文件]  :q  :q!  :wq  :x  :数字(跳到该行),  Esc 取消
 *
 * 实现要点:
 *   - 终端切到原始模式(sys_consmode), 按键逐字节读取, 屏幕用ANSI转义序列绘制
 *   - 窗口大小向终端查询 (串口是80x24); 大小改变时收到SIGWINCH, 重画整个屏幕
 *   - 每次按键后整屏重绘: 先在内存里拼好一整屏, 再一次write输出
 *   - Esc和方向键共用前缀: 方向键是 "ESC [ A" 等。读到ESC后用sys_cons_wait等待最多1个时钟滴答,
 *     后续字节紧跟着到来就解析成方向键等键码(getkey), 否则是单独的Esc。因此插入模式里方向键只移动光标
 *   - 文本存放在固定大小的二维数组里 (bss段), 得益于懒分配, 只有真正用到的行才占用物理页
 *   - 使用终端的备用屏幕(ESC[?1049h), 退出后恢复shell原来的屏幕内容
 */
#include "help.h"

#define MAXCOLS   500
#define TEXT_ROWS (rows - 1)   // 最后一行是状态栏/命令行
static int rows = 24, cols = 80;
static volatile int resized;
#define MAXLINES  2000
#define LINELEN   256          // 每行最多LINELEN-1个字符

enum { NORMAL, INSERT, CMDLINE };

static char text[MAXLINES][LINELEN];
static int linelen[MAXLINES];
static int nlines = 1;
static int cy, cx;             // 光标所在的行和列 (文本坐标)
static int rowoff, coloff;     // 屏幕左上角对应的文本坐标
static int mode = NORMAL;
static int dirty;              // 有没有未保存的修改
static char filename[MAXLEN_STR + 1];
static char cmd[64];
static int cmdlen;
static char msg[MAXCOLS + 1];
static char yank[LINELEN];
static int yanklen = -1;       // -1表示剪贴板为空
static char pending;           // 等待第二个字符的命令: 'd' 'y' 'g'

/* ---------------- 输出缓冲 ---------------- */

static char ob[8192];
static int olen;

/* 写屏幕; 窗口大小改变的信号可能让一次write只写了一部分, 要接着写完 */
static void emit(int n)
{
	int done = 0, w;
	while (done < n && (w = (int)sys_write(STDOUT, n - done, ob + done)) > 0)
		done += w;
}

static void flush(void)
{
	emit(olen);
	olen = 0;
}

static void out(const char *s, int n)
{
	for (int i = 0; i < n; i++) {
		if (olen == (int)sizeof(ob)) {
			flush();
		}
		ob[olen++] = s[i];
	}
}

static void outs(const char *s) { out(s, strlen(s)); }

static void outnum(int n)
{
	char b[12];
	int i = 11;
	b[i] = '\0';
	do {
		b[--i] = '0' + n % 10;
		n /= 10;
	} while (n > 0);
	outs(b + i);
}

static char *itoa(int n, char *b) // b至少12字节
{
	int i = 11;
	b[i] = '\0';
	do {
		b[--i] = '0' + n % 10;
		n /= 10;
	} while (n > 0);
	return b + i;
}

static void set_msg(const char *a, const char *b, const char *c)
{
	int n = 0;
	const char *parts[3] = {a, b, c};
	for (int k = 0; k < 3; k++)
		for (const char *p = parts[k]; p && *p && n < MAXCOLS; p++)
			msg[n++] = *p;
	msg[n] = '\0';
}

/* ---------------- 绘制 ---------------- */

static int max_cx(void)
{
	// 普通模式光标停在最后一个字符上, 插入模式可以停在行尾之后
	int len = linelen[cy];
	if (mode == INSERT)
		return len;
	return len > 0 ? len - 1 : 0;
}

static void clamp(void)
{
	if (cy < 0) cy = 0;
	if (cy >= nlines) cy = nlines - 1;
	if (cx > max_cx()) cx = max_cx();
	if (cx < 0) cx = 0;

	if (cy < rowoff) rowoff = cy;
	if (cy >= rowoff + TEXT_ROWS) rowoff = cy - TEXT_ROWS + 1;
	if (cx < coloff) coloff = cx;
	if (cx >= coloff + cols) coloff = cx - cols + 1;
}

static void draw(void)
{
	clamp();
	outs("\033[?25l\033[H"); // 隐藏光标, 回到左上角

	for (int r = 0; r < TEXT_ROWS; r++) {
		int l = rowoff + r;
		if (l < nlines) {
			for (int c = coloff; c < linelen[l] && c < coloff + cols; c++) {
				char ch = text[l][c];
				if (ch == '\t')
					ch = ' ';      // 制表符按一个空格显示
				else if (ch < 32 || ch == 127)
					ch = '?';
				out(&ch, 1);
			}
		} else {
			outs("~");
		}
		outs("\033[K\r\n");
	}

	// 状态栏: 先拼到st里, 最多COLS-1列 (写满最后一列可能让终端自动换行并滚屏)
	char st[MAXCOLS * 2];
	int n = 0;
#define ST_ADD(str) for (const char *q_ = (str); *q_ && n < cols - 1; q_++) st[n++] = *q_
	if (mode == CMDLINE) {
		st[n++] = ':';
		for (int i = 0; i < cmdlen && n < cols - 1; i++)
			st[n++] = cmd[i];
	} else if (msg[0]) {
		ST_ADD(msg);
	} else {
		char num[12];
		ST_ADD(mode == INSERT ? " -- INSERT -- " : " ");
		ST_ADD(filename[0] ? filename : "[No Name]");
		ST_ADD(dirty ? " [+]" : "");
		ST_ADD("    line ");
		ST_ADD(itoa(cy + 1, num));
		ST_ADD("/");
		ST_ADD(itoa(nlines, num));
		ST_ADD(", col ");
		ST_ADD(itoa(cx + 1, num));
		while (n < cols - 1)
			st[n++] = ' ';
	}
#undef ST_ADD
	if (mode != CMDLINE && !msg[0])
		outs("\033[7m"); // 文件信息用反色显示
	out(st, n);
	outs("\033[0m\033[K");

	// 把光标放到正确的位置
	outs("\033[");
	if (mode == CMDLINE) {
		outnum(rows);
		outs(";");
		outnum(cmdlen + 2);
	} else {
		outnum(cy - rowoff + 1);
		outs(";");
		outnum(cx - coloff + 1);
	}
	outs("H\033[?25h");
	flush();
}

/* ---------------- 文本操作 ---------------- */

static int insert_line(int at) // 在at处插入一个空行, 返回0成功
{
	if (nlines >= MAXLINES) {
		set_msg("too many lines", 0, 0);
		return -1;
	}
	for (int i = nlines; i > at; i--) {
		memmove(text[i], text[i - 1], linelen[i - 1]);
		linelen[i] = linelen[i - 1];
	}
	linelen[at] = 0;
	nlines++;
	dirty = 1;
	return 0;
}

static void delete_line(int at)
{
	if (nlines == 1) {
		linelen[0] = 0;
	} else {
		for (int i = at; i < nlines - 1; i++) {
			memmove(text[i], text[i + 1], linelen[i + 1]);
			linelen[i] = linelen[i + 1];
		}
		nlines--;
	}
	dirty = 1;
}

static void insert_char(char c)
{
	int len = linelen[cy];
	if (len >= LINELEN - 1) {
		set_msg("line too long", 0, 0);
		return;
	}
	for (int i = len; i > cx; i--)
		text[cy][i] = text[cy][i - 1];
	text[cy][cx++] = c;
	linelen[cy]++;
	dirty = 1;
}

static void delete_char(int at) // 删除当前行at处的字符
{
	if (at < 0 || at >= linelen[cy])
		return;
	for (int i = at; i < linelen[cy] - 1; i++)
		text[cy][i] = text[cy][i + 1];
	linelen[cy]--;
	dirty = 1;
}

static void split_line(void) // 插入模式回车: 光标后的内容移到新的一行
{
	if (insert_line(cy + 1) < 0)
		return;
	int rest = linelen[cy] - cx;
	memmove(text[cy + 1], text[cy] + cx, rest);
	linelen[cy + 1] = rest;
	linelen[cy] = cx;
	cy++;
	cx = 0;
}

static void join_prev(void) // 插入模式在行首退格: 合并到上一行
{
	if (cy == 0)
		return;
	int plen = linelen[cy - 1];
	if (plen + linelen[cy] > LINELEN - 1) {
		set_msg("line too long", 0, 0);
		return;
	}
	memmove(text[cy - 1] + plen, text[cy], linelen[cy]);
	linelen[cy - 1] += linelen[cy];
	delete_line(cy);
	cy--;
	cx = plen;
}

/* ---------------- 文件读写 ---------------- */

static void load(void)
{
	nlines = 1;
	linelen[0] = 0;
	uint32 fd = sys_open(filename, OPEN_READ);
	if (fd == (uint32)-1) {
		set_msg("\"", filename, "\" [New File]");
		return;
	}
	file_stat_t st;
	if (sys_fstat(fd, &st) == (uint32)-1 || st.type != TYPE_DATA) {
		sys_close(fd);
		set_msg("\"", filename, "\" is not a regular file");
		filename[0] = '\0';
		return;
	}

	static char buf[4096];
	uint32 n;
	int split = 0, full = 0, total = 0, ends_with_nl = 0;
	while (!full && (n = sys_read(fd, sizeof(buf), buf)) > 0) {
		for (uint32 i = 0; i < n; i++) {
			char c = buf[i];
			total++;
			ends_with_nl = (c == '\n');
			if (c == '\n' || linelen[nlines - 1] == LINELEN - 1) {
				if (nlines == MAXLINES) {
					full = 1;
					break;
				}
				if (c != '\n')
					split = 1;
				linelen[nlines++] = 0;
				if (c == '\n')
					continue;
			}
			text[nlines - 1][linelen[nlines - 1]++] = c;
		}
	}
	sys_close(fd);
	// 文件以换行结尾时, 最后多出来的空行不算一行
	if (ends_with_nl && nlines > 1 && linelen[nlines - 1] == 0)
		nlines--;

	if (full)
		set_msg("file too large: only the first lines were loaded", 0, 0);
	else if (split)
		set_msg("long lines were split", 0, 0);
	else
		set_msg("\"", filename, "\" loaded");
	(void)total;
}

static int save(void)
{
	if (filename[0] == '\0') {
		set_msg("no file name (use :w name)", 0, 0);
		return -1;
	}
	uint32 fd = sys_open(filename, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	if (fd == (uint32)-1) {
		set_msg("cannot write \"", filename, "\"");
		return -1;
	}
	int empty = (nlines == 1 && linelen[0] == 0);
	for (int i = 0; i < nlines && !empty; i++) {
		if (sys_write(fd, linelen[i], text[i]) != (uint32)linelen[i] || sys_write(fd, 1, "\n") != 1) {
			sys_close(fd);
			set_msg("write error", 0, 0);
			return -1;
		}
	}
	sys_close(fd);
	dirty = 0;
	set_msg("\"", filename, "\" written");
	return 0;
}

/* ---------------- 退出 ---------------- */

static void quit(void)
{
	outs("\033[2J\033[H\033[?1049l"); // 清屏并回到主屏幕
	flush();
	sys_consmode(0);
	sys_exit(0);
}

/* ---------------- 命令行 ---------------- */

static void run_cmd(void)
{
	cmd[cmdlen] = '\0';
	mode = NORMAL;
	char *c = cmd;
	while (*c == ' ')
		c++;

	if (*c >= '0' && *c <= '9') {
		cy = atoi(c) - 1;
		return;
	}
	if (strcmp(c, "q") == 0) {
		if (dirty)
			set_msg("No write since last change (add ! to override)", 0, 0);
		else
			quit();
	} else if (strcmp(c, "q!") == 0) {
		quit();
	} else if (strcmp(c, "wq") == 0 || strcmp(c, "x") == 0) {
		if (save() == 0)
			quit();
	} else if (c[0] == 'w' && (c[1] == '\0' || c[1] == ' ')) {
		char *name = c + 1;
		while (*name == ' ')
			name++;
		if (*name) {
			if (strlen(name) > MAXLEN_STR) {
				set_msg("file name too long", 0, 0);
				return;
			}
			strcpy(filename, name);
		}
		save();
	} else if (*c) {
		set_msg("Not an editor command: ", c, 0);
	}
}

/* ---------------- 按键处理 ---------------- */

/* 方向键等转义序列解析后的键码 (不和任何单字节冲突) */
enum {
	KEY_ESC = 27,
	KEY_UP = 1000, KEY_DOWN, KEY_RIGHT, KEY_LEFT, KEY_HOME, KEY_END, KEY_DEL,
};

#define ESC_WAIT_TICKS 1   // 读到ESC后等待后续字节的时间 (1个滴答, 最多约0.1秒)

static int unget = -1;     // 读多了的一个字节, 下次getkey时先返回它

static void on_resize(int sig)
{
	resized = 1;
}

/* 向终端查询窗口大小; 查不到时 (例如标准输入不是终端) 保持80x24 */
static void query_size(void)
{
	int size = sys_ttyctl(STDIN, TTY_GWINSZ, 0);
	if (size <= 0)
		return;
	rows = size >> 16;
	cols = size & 0xffff;
	if (rows < 2)
		rows = 2;
	if (cols > MAXCOLS)
		cols = MAXCOLS;
}

/* 窗口大小变了: 重新查询, 清屏, 重画 */
static void redraw(void)
{
	resized = 0;
	query_size();
	outs("\033[2J");
	draw();
}

static int getch(void)
{
	if (unget >= 0) {
		int c = unget;
		unget = -1;
		return c;
	}
	char c;
	for (;;) {
		if (resized)
			redraw();
		if (sys_read(STDIN, 1, &c) == 1)
			return (uint8)c;
		if (!resized)
			quit(); // 输入结束
	}
}

/*
    读一个按键: 普通字符直接返回; ESC开头的转义序列解析成KEY_xxx
    终端发送转义序列时几个字节是连续到来的, 所以读到ESC后只要短暂等待(sys_cons_wait):
    等到了'['就继续解析; 超时说明用户单独按了Esc
*/
static int getkey(void)
{
	int c = getch();
	if (c != 27)
		return c;
	if (unget < 0 && sys_cons_wait(ESC_WAIT_TICKS) == 0)
		return KEY_ESC;
	int c1 = getch();
	if (c1 != '[') {          // 不是CSI序列(例如Alt+键): 当作Esc, 这个字节留给下一次
		unget = c1;
		return KEY_ESC;
	}
	int c2 = getch();
	switch (c2) {
	case 'A': return KEY_UP;
	case 'B': return KEY_DOWN;
	case 'C': return KEY_RIGHT;
	case 'D': return KEY_LEFT;
	case 'H': return KEY_HOME;
	case 'F': return KEY_END;
	default:
		if (c2 >= '0' && c2 <= '9' && getch() == '~') {
			if (c2 == '3') return KEY_DEL;
			if (c2 == '1' || c2 == '7') return KEY_HOME;
			if (c2 == '4' || c2 == '8') return KEY_END;
		}
		return -1; // 不认识的序列: 忽略
	}
}

/* 各模式共用的光标移动键, 处理了返回1 */
static int move_key(int c)
{
	switch (c) {
	case KEY_UP:    cy--; break;
	case KEY_DOWN:  cy++; break;
	case KEY_LEFT:  cx--; break;
	case KEY_RIGHT: cx++; break;
	case KEY_HOME:  cx = 0; break;
	case KEY_END:   cx = linelen[cy]; break;
	case KEY_DEL:   delete_char(cx); break;
	default: return 0;
	}
	return 1;
}

static void normal_key(int c)
{
	if (pending) {
		char p = pending;
		pending = 0;
		if (p == 'd' && c == 'd') {
			memmove(yank, text[cy], linelen[cy]);
			yanklen = linelen[cy];
			delete_line(cy);
		} else if (p == 'y' && c == 'y') {
			memmove(yank, text[cy], linelen[cy]);
			yanklen = linelen[cy];
			set_msg("1 line yanked", 0, 0);
		} else if (p == 'g' && c == 'g') {
			cy = 0;
		}
		return;
	}

	switch (c) {
	case 'h': case 127: case 8: cx--; break;
	case 'l': case ' ': cx++; break;
	case 'j': cy++; break;
	case 'k': cy--; break;
	case '0': cx = 0; break;
	case '$': cx = linelen[cy]; break;
	case 'G': cy = nlines - 1; break;
	case 'x': delete_char(cx); break;
	case 'd': case 'y': case 'g': pending = c; break;
	case 'p': case 'P':
		if (yanklen >= 0) {
			int at = c == 'p' ? cy + 1 : cy;
			if (insert_line(at) == 0) {
				memmove(text[at], yank, yanklen);
				linelen[at] = yanklen;
				cy = at;
				cx = 0;
			}
		}
		break;
	case 'i': mode = INSERT; break;
	case 'a': mode = INSERT; if (linelen[cy] > 0) cx++; break;
	case 'I': mode = INSERT; cx = 0; break;
	case 'A': mode = INSERT; cx = linelen[cy]; break;
	case 'o':
		if (insert_line(cy + 1) == 0) {
			cy++;
			cx = 0;
			mode = INSERT;
		}
		break;
	case 'O':
		if (insert_line(cy) == 0) {
			cx = 0;
			mode = INSERT;
		}
		break;
	case ':': mode = CMDLINE; cmdlen = 0; break;
	default: move_key(c); break;   // 方向键等; 单独的Esc在普通模式下什么也不做
	}
}

static void insert_key(int c)
{
	if (c == KEY_ESC) {   // Esc: 回到普通模式, 光标左移一格 (和vim一致)
		mode = NORMAL;
		cx--;
	} else if (move_key(c)) {
		// 方向键/Home/End/Delete: 留在插入模式
	} else if (c == '\n') {
		split_line();
	} else if (c == 127 || c == 8) {
		if (cx > 0)
			delete_char(--cx);
		else
			join_prev();
	} else if (c == '\t' || (c >= 32 && c < 127)) {
		insert_char((char)c);
	}
}

static void cmdline_key(int c)
{
	if (c == KEY_ESC) {
		mode = NORMAL;
	} else if (c == '\n') {
		run_cmd();
	} else if (c == 127 || c == 8) {
		if (cmdlen == 0)
			mode = NORMAL;
		else
			cmdlen--;
	} else if (c >= 32 && c < 127 && cmdlen < (int)sizeof(cmd) - 1) {
		cmd[cmdlen++] = (char)c;
	}
}

void main(int argc, char *argv[])
{
	if (argc > 1) {
		if (strlen(argv[1]) > MAXLEN_STR) {
			fprintf(STDERR, "vim: file name too long\n");
			sys_exit(1);
		}
		strcpy(filename, argv[1]);
		load();
	}

	sys_consmode(1);
	signal(SIGWINCH, on_resize);
	query_size();
	outs("\033[?1049h\033[2J"); // 切换到备用屏幕
	for (;;) {
		draw();
		int c = getkey();
		if (c < 0)
			continue;
		if (mode != CMDLINE)
			msg[0] = '\0';
		if (mode == NORMAL)
			normal_key(c);
		else if (mode == INSERT)
			insert_key(c);
		else
			cmdline_key(c);
	}
}
