/*
 * 来源: 本项目原创，拓展十九（编程助手 astracode）。GPL v2。
 * 参考: 接口依据 DeepSeek 与 OpenAI 公开的 Chat Completions 文档; 界面的风格参考了 Claude Code 的命令行界面。
 */
/*
 * astracode: 在终端里与AI对话的编程助手。AI可以读写Astra磁盘上的文件, 运行命令
 *
 *   astracode      进入对话; /help 查看用法, /clear 清空上下文, /mode 切换是否逐项确认, Ctrl-D 退出
 *
 * 结构:
 *   - 对话记录就是请求里的messages数组, 直接保存为JSON文本, 每次只在末尾追加; 太长时请用户/clear, 不做压缩
 *   - 一轮对话 (turn): 发送全部记录 -> 收到回答 -> 回答里要求调用工具就执行, 把结果追加进去再发送, 直到不再调用工具
 *   - 修改文件和运行命令之前要用户同意; /mode auto 之后自动同意, 仍然显示内容, 按Esc可以停下
 *   - Astra没有TLS: 请求用HTTP发给宿主机上的代理 (tools/astracode_proxy.py), 由它转成HTTPS
 *   - 整个程序运行期间终端处于原始模式 (中文输入、随时按Esc中断都由这里处理), 只有运行命令时恢复行模式
 */
#include "json.h"

#define CONF_PATH    "/etc/astracode.conf"
#define PROXY_DEFAULT "http://10.0.2.2:8100"

#define MSG_CAP      (512 * 1024)   // 对话记录的上限 (大约15万token)
#define MSG_RESERVE  (64 * 1024)    // 剩余空间不足这么多时, 不再开始新的一轮
#define RESP_CAP     (1024 * 1024)  // 一次回答的上限
#define TEXT_CAP     (256 * 1024)   // 工具参数、可以编辑的文件大小的上限
#define RESULT_CAP   (24 * 1024)    // 一次工具调用交给AI的结果的上限
#define MAX_STEPS    30             // 一轮对话里最多请求这么多次, 防止一直循环
#define CMD_TIMEOUT  60             // 命令默认的时限 (秒)
#define CMD_OUT_MAX  (4 * 1024 * 1024) // 命令的输出超过这么多就结束它

/* 颜色 */
#define DIM    "\033[90m"
#define BOLD   "\033[1m"
#define RESET  "\033[0m"
#define ORANGE "\033[38;5;209m"
#define RED    "\033[31m"
#define GREEN  "\033[32m"
#define CYAN   "\033[36m"

static char *msgs, *resp, *args, *text_a, *text_b, *file_buf; // 在堆上, 用到的部分才占用物理页
static uint32 msg_len;
static int msg_full;             // 放不下了, 记录已经不完整, 必须/clear
static int tokens;               // 最近一次请求的token数
static int cols = 80;            // 可以使用的列数 (留出最后一列, 避免终端自动换行)
static volatile int resized;
static int cancelled;            // 用户中断了这一轮
static int auto_mode;            // /mode auto: 不逐项询问, 全部同意

/* ---------------- 输出 ---------------- */

/* 攒在一起一次写出, 重画输入框时不闪烁 */
static char out[4096];
static uint32 out_len;

static void flush(void)
{
	if (out_len > 0)
		sys_write(STDOUT, out_len, out);
	out_len = 0;
}

static void put_bytes(char *s, uint32 n)
{
	if (out_len + n > sizeof(out))
		flush();
	if (n > sizeof(out)) {
		sys_write(STDOUT, n, s);
		return;
	}
	memmove(out + out_len, s, n);
	out_len += n;
}

static void put(char *s) { put_bytes(s, strlen(s)); }

static void put_int(int n)
{
	char buf[12];
	int i = sizeof(buf);
	uint32 u = n < 0 ? 0 : n;
	do
		buf[--i] = '0' + u % 10;
	while ((u /= 10) > 0);
	put_bytes(buf + i, sizeof(buf) - i);
}

/* 字符在终端里占几列: 中日韩文字和表情是2, 组合符号是0 */
static int cp_width(uint32 c)
{
	if ((c >= 0x300 && c < 0x370) || (c >= 0x200b && c <= 0x200f) || (c >= 0xfe00 && c <= 0xfe0f))
		return 0;
	return (c >= 0x1100 && c < 0x1160) || (c >= 0x2e80 && c < 0xa4d0) || (c >= 0xac00 && c < 0xd7a4) ||
	       (c >= 0xf900 && c < 0xfb00) || (c >= 0xfe30 && c < 0xfe70) || (c >= 0xff00 && c < 0xff61) ||
	       (c >= 0xffe0 && c < 0xffe7) || (c >= 0x1f300 && c < 0x1fb00) || (c >= 0x20000 && c < 0x40000) ? 2 : 1;
}

/*
 * 取s处的一个字符, 得到它的字节数和宽度; 返回0表示不能原样输出, 应显示成'?'
 * 文件内容、命令输出和AI的回答都不可信: 其中的控制字符 (ESC等) 如果原样输出, 就能改写屏幕, 让用户看错要同意的内容
 */
static int printable(char *s, uint32 len, int *n, int *w)
{
	uint32 cp;
	*n = utf8_decode(s, len, &cp);
	*w = 1;
	/* U+202A~202E、2066~2069会颠倒显示顺序 */
	if (*n == 0 || cp < 32 || (cp >= 127 && cp < 160) || (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069)) {
		if (*n == 0)
			*n = 1;
		return 0;
	}
	*w = cp_width(cp);
	return 1;
}

static void put_char(char *s, int n, int ok)
{
	if (ok)
		put_bytes(s, n);
	else
		put(*s == '\t' ? " " : "?");
}

static void rule(void)
{
	put(DIM);
	for (int i = 0; i < cols; i++)
		put("─");
	put(RESET "\r\n");
}

static void error_line(char *a, char *b)
{
	put(RED "  └ ");
	put(a);
	put(b);
	put(RESET "\r\n");
	flush();
}

/*
 * 显示几行文字: 每行前面是prefix, 超出屏幕的部分折行 (wrap) 或截断
 * 最多max行, 返回没有显示的行数
 */
static int put_lines(char *s, uint32 len, char *prefix, char *color, int max, int wrap)
{
	int left = 0, shown = 0, room = cols - strlen(prefix);
	if (len > 0 && s[len - 1] == '\n')
		len--;
	for (uint32 i = 0; i <= len; shown++) {
		uint32 end = i;
		while (end < len && s[end] != '\n')
			end++;
		if (shown >= max)
			left++;
		else {
			int col = 0;
			put(prefix);
			put(color);
			while (i < end) {
				int n, w, ok = printable(s + i, end - i, &n, &w);
				if (s[i] == '\r' && i + 1 == end)
					break;
				if (col + w > room - (wrap ? 0 : 1)) {
					if (!wrap) {
						put("…");
						break;
					}
					put(RESET "\r\n");
					put(prefix);
					put(color);
					col = 0;
				}
				put_char(s + i, n, ok);
				col += w;
				i += n;
			}
			put(RESET "\r\n");
		}
		i = end + 1;
	}
	return left;
}

static void put_more(int left)
{
	if (left > 0) {
		put(DIM "    … +");
		put_int(left);
		put(left == 1 ? " line" RESET "\r\n" : " lines" RESET "\r\n");
	}
}

/* 从s到下一个空白或宽字符为止的宽度: 英文单词不从中间折行 */
static int word_width(char *s, uint32 len)
{
	int total = 0, n, w;
	for (uint32 i = 0; i < len && s[i] != ' '; i += n) {
		printable(s + i, len - i, &n, &w);
		if (w == 2)
			break;
		if (s[i] != '`' && s[i] != '*')
			total += w;
	}
	return total;
}

/* 显示AI的回答: 处理标题、列表、粗体、行内代码和代码块这几种常见的Markdown, 其余原样显示 */
static void put_answer(char *s)
{
	int code = 0, first = 1;
	while (*s) {
		uint32 len = 0;
		while (s[len] && s[len] != '\n')
			len++;
		char *line = s;
		s += len + (s[len] == '\n');
		uint32 k = 0;
		while (k < len && line[k] == ' ')
			k++;
		if (len - k >= 3 && strncmp(line + k, "```", 3) == 0) {
			code = !code;
			continue;
		}
		if (first && k == len)
			continue; // 开头的空行
		if (code) {
			if (first)
				put("● \r\n");
			first = 0;
			put_lines(line, len, "    ", CYAN, 1, 1);
			continue;
		}
		put(first ? "● " : "  ");
		first = 0;
		int col = 2, bold = 0, tick = 0, start = 1, heading = 0;
		while (k + heading < len && line[k + heading] == '#')
			heading++;
		uint32 i = 0;
		if (heading > 0 && heading <= 6 && line[k + heading] == ' ') {
			i = k + heading + 1;
			put(BOLD);
		} else
			heading = 0;
		while (i < len) {
			if (!heading && i == k && k + 1 < len && (line[i] == '-' || line[i] == '*') && line[i + 1] == ' ') {
				put("•");
				col++;
				i++;
				continue;
			}
			if (!tick && line[i] == '*' && i + 1 < len && line[i + 1] == '*') {
				bold = !bold;
				put(bold || heading ? BOLD : "\033[22m");
				i += 2;
				continue;
			}
			if (line[i] == '`') {
				tick = !tick;
				put(tick ? CYAN : "\033[39m");
				i++;
				continue;
			}
			int n, w, ok = printable(line + i, len - i, &n, &w);
			int need = start && w == 1 && line[i] != ' ' ? word_width(line + i, len - i) : w;
			if (col + w > cols || (col + need > cols && need < cols - 2)) {
				put("\r\n  ");
				col = 2;
				if (line[i] == ' ') { // 折行处的空格不显示
					i++;
					start = 1;
					continue;
				}
			}
			put_char(line + i, n, ok);
			start = line[i] == ' ' || w == 2;
			col += w;
			i += n;
		}
		put(RESET "\r\n");
	}
	put("\r\n");
	flush();
}

/* ---------------- 按键 ---------------- */

enum { KEY_EOF = -1, KEY_NONE = -2, KEY_ESC = 1000, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_DEL };

static void on_resize(int sig) { resized = 1; }

static void query_size(void)
{
	int size = sys_ttyctl(STDIN, TTY_GWINSZ, 0);
	resized = 0;
	if (size > 0)
		cols = size & 0xffff;
	else
		cols = 80;
	cols = cols < 24 ? 23 : cols - 1;
}

static int getch(void)
{
	char c;
	while (sys_read(STDIN, 1, &c) != 1)
		if (!resized)
			return KEY_EOF;
		else
			return KEY_NONE; // 窗口大小变了, 让调用者重画
	return (uint8)c;
}

static int getkey(void)
{
	int c = getch();
	if (c != 27)
		return c;
	if (sys_cons_wait(1) == 0) // 后面没有紧跟着的字节: 单独按下的Esc
		return KEY_ESC;
	c = getch();
	if (c != '[' && c != 'O')
		return KEY_NONE;
	int num = 0;
	while ((c = getch()) == ';' || (c >= '0' && c <= '9'))
		num = c == ';' ? 0 : num * 10 + c - '0';
	switch (c) {
	case 'A': return KEY_UP;
	case 'B': return KEY_DOWN;
	case 'C': return KEY_RIGHT;
	case 'D': return KEY_LEFT;
	case 'H': return KEY_HOME;
	case 'F': return KEY_END;
	case '~': return num == 3 ? KEY_DEL : num == 1 || num == 7 ? KEY_HOME : num == 4 || num == 8 ? KEY_END : KEY_NONE;
	}
	return KEY_NONE;
}

/* 等待回答期间按下了Esc或Ctrl-C; 其他按键丢掉 */
static int pressed_cancel(void)
{
	while (sys_cons_wait(0) > 0) {
		int c = getkey();
		if (c == KEY_ESC || c == 3)
			return 1;
		if (c == KEY_EOF)
			return 1;
	}
	return 0;
}

/* 等待时的动画: 一行文字, 原地重画 */
static void spinner(char *what, char *how, uint64 start)
{
	static char *frames[] = {"·", "✢", "✶", "✻", "✶", "✢"};
	uint64 now = sys_uptime();
	put("\r\033[K" ORANGE);
	put(frames[now / 2 % 6]);
	put(" ");
	put(what);
	put("…" DIM " (");
	put_int((int)((now - start) / 10));
	put("s · ");
	put(how);
	put(")" RESET);
	flush();
}

static void spinner_clear(void)
{
	put("\r\033[K");
	flush();
}

/* ---------------- 输入框 ---------------- */

#define INPUT_MAX 1024
#define HIST_MAX  16
static char input[INPUT_MAX];
static int in_len, in_pos;
static char hist[HIST_MAX][INPUT_MAX];
static int nhist;
static int box_row;          // 光标在输入框的第几行 (上边线是0), 重画时先回到上边线

static char *model;

static void box_top(void)    // 回到上边线并清除下面的内容
{
	put("\r");
	if (box_row > 0) {
		put("\033[");
		put_int(box_row);
		put("A");
	}
	put("\033[J");
	box_row = 0;
}

static void box_draw(char *hint)
{
	int row = 1, col = 2, cur_row = 1, cur_col = 2;
	box_top();
	rule();
	put(BOLD "> " RESET);
	for (int i = 0; i <= in_len;) {
		int n = 1, w = 1, ok = i < in_len ? printable(input + i, in_len - i, &n, &w) : 0;
		if (col + w > cols) {
			put("\r\n  ");
			row++;
			col = 2;
		}
		if (i == in_pos) {
			cur_row = row;
			cur_col = col;
		}
		if (i < in_len)
			put_char(input + i, n, ok);
		col += w;
		i += n;
	}
	put("\r\n");
	rule();
	put(DIM "  ");
	if (hint)
		put(hint);
	else {
		put(model);
		put(" · ");
		put_int(tokens);
		put(" tokens · ");
		put(auto_mode ? ORANGE "auto mode" RESET DIM : "ask mode");
		put(" · /help");
	}
	put(RESET);
	/* 现在在第row+2行, 移到编辑位置 */
	put("\033[");
	put_int(row + 2 - cur_row);
	put("A\r\033[");
	put_int(cur_col);
	put("C");
	box_row = cur_row;
	flush();
}

static int char_before(int pos) // 前一个字符的起点
{
	do
		pos--;
	while (pos > 0 && ((uint8)input[pos] & 0xc0) == 0x80);
	return pos;
}

static int char_after(int pos)
{
	do
		pos++;
	while (pos < in_len && ((uint8)input[pos] & 0xc0) == 0x80);
	return pos;
}

static void input_erase(int from, int to)
{
	memmove(input + from, input + to, in_len - to + 1);
	in_len -= to - from;
	in_pos = from;
}

/* 读入一个完整的字符再插入: 一个汉字是3个字节 */
static void input_insert(int c)
{
	char ch[4];
	uint32 cp;
	int n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 0;
	ch[0] = (char)c;
	for (int i = 1; i < n; i++)
		ch[i] = (char)getch();
	if (n == 0 || utf8_decode(ch, n, &cp) != n || in_len + n >= INPUT_MAX)
		return;
	for (int i = in_len; i >= in_pos; i--)
		input[i + n] = input[i];
	memmove(input + in_pos, ch, n);
	in_len += n;
	in_pos += n;
}

/* 读一条用户输入到input; 返回0表示退出 */
static int read_input(void)
{
	int h = nhist, c;
	char *hint = NULL;
	in_len = in_pos = box_row = 0;
	input[0] = 0;
	while (1) {
		if (sys_cons_wait(0) == 0) // 粘贴时等一批字节到齐再画
			box_draw(hint);
		c = getkey();
		if (resized)
			query_size();
		if (c == KEY_NONE)
			continue;
		hint = NULL;
		if (c == KEY_EOF || (c == 4 && in_len == 0)) {
			box_top();
			flush();
			return 0;
		}
		if (c == '\n') {
			if (in_len > 0)
				break;
		} else if (c == 3) { // Ctrl-C: 清空; 已经是空的就提示怎么退出
			if (in_len == 0)
				hint = "Press Ctrl-D to exit";
			in_len = in_pos = 0;
			input[0] = 0;
		} else if (c == 127 || c == 8) {
			if (in_pos > 0)
				input_erase(char_before(in_pos), in_pos);
		} else if (c == KEY_DEL || c == 4) {
			if (in_pos < in_len)
				input_erase(in_pos, char_after(in_pos));
		} else if (c == 21) { // Ctrl-U
			input_erase(0, in_pos);
		} else if (c == 11) { // Ctrl-K
			input_erase(in_pos, in_len);
		} else if (c == KEY_LEFT) {
			if (in_pos > 0)
				in_pos = char_before(in_pos);
		} else if (c == KEY_RIGHT) {
			if (in_pos < in_len)
				in_pos = char_after(in_pos);
		} else if (c == KEY_HOME || c == 1) {
			in_pos = 0;
		} else if (c == KEY_END || c == 5) {
			in_pos = in_len;
		} else if (c == KEY_UP || c == KEY_DOWN) {
			if (c == KEY_UP ? h > 0 : h < nhist) {
				h += c == KEY_UP ? -1 : 1;
				strcpy(input, h < nhist ? hist[h] : "");
				in_len = in_pos = strlen(input);
			}
		} else if (c == '\t') {
			input_insert(' ');
		} else if (c >= 32 && c < 256)
			input_insert(c);
	}
	/* 输入框换成一条普通的记录 */
	box_top();
	put_lines(input, in_len, "> ", DIM, 1, 1);
	put("\r\n");
	flush();
	if (nhist == 0 || strcmp(hist[nhist - 1], input) != 0) {
		if (nhist == HIST_MAX) {
			memmove(hist[0], hist[1], sizeof(hist) - sizeof(hist[0]));
			nhist--;
		}
		strcpy(hist[nhist++], input);
	}
	return 1;
}

/* ---------------- 配置 ---------------- */

static char conf[4096 + 1];
static char *base_url = "", *api_key = "", *proxy = "";
static netaddr_t proxy_addr;

static void die(char *a, char *b)
{
	fprintf(STDERR, "astracode: %s%s\n", a, b);
	sys_exit(1);
}

static void load_conf(void)
{
	uint32 fd = sys_open(CONF_PATH, OPEN_READ);
	int n = fd == (uint32)-1 ? -1 : (int)sys_read(fd, sizeof(conf) - 1, conf);
	model = "";
	if (n < 0)
		die("cannot read ", CONF_PATH);
	if (n == sizeof(conf) - 1)
		die(CONF_PATH, " is too large");
	sys_close(fd);
	struct { char *key, **value; } keys[] = {
		{"BASE_URL", &base_url}, {"API_KEY", &api_key}, {"MODEL", &model}, {"PROXY", &proxy}};
	for (char *p = conf, *next; p; p = next) {
		if ((next = strchr(p, '\n')) != NULL)
			*next++ = 0;
		while (*p == ' ' || *p == '\t')
			p++;
		char *v = strchr(p, '=');
		if (*p == '#' || v == NULL)
			continue;
		char *e = v;
		while (e > p && e[-1] == ' ')
			e--;
		*e = 0;
		for (v++; *v == ' ' || *v == '\t'; v++)
			;
		for (e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'); e--)
			;
		if (e - v >= 2 && (*v == '"' || *v == '\'') && e[-1] == *v)
			v++, e--;
		*e = 0;
		for (uint32 i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
			if (strcmp(p, keys[i].key) == 0) {
				for (char *q = v; *q; q++)
					if ((uint8)*q <= 32 || (uint8)*q >= 127)
						die("bad character in the value of ", p);
				if (strlen(v) > 300)
					die("the value is too long: ", p);
				*keys[i].value = v;
			}
	}
	if (*base_url == 0 || *api_key == 0 || *model == 0) {
		fprintf(STDERR, "astracode: not configured, missing:%s%s%s\n", *base_url ? "" : " BASE_URL",
			*api_key ? "" : " API_KEY", *model ? "" : " MODEL");
		fprintf(STDERR, "  now:       vim %s\n", CONF_PATH);
		fprintf(STDERR, "  for good:  edit src/user/sysroot/etc/astracode.conf on the host, then make run\n");
		sys_exit(1);
	}
	if (*proxy == 0)
		proxy = PROXY_DEFAULT;
	char host[256], *p = proxy;
	if (strncmp(p, "http://", 7) == 0)
		p += 7;
	if (strlen(p) >= (int)sizeof(host))
		die("bad PROXY in ", CONF_PATH);
	strcpy(host, p);
	if ((p = strchr(host, '/')) != NULL)
		*p = 0;
	int port = 80;
	if ((p = strchr(host, ':')) != NULL) {
		*p = 0;
		port = atoi(p + 1);
	}
	if (port <= 0 || port > 65535 || host_resolve(host, &proxy_addr.ip) < 0)
		die("bad PROXY in ", CONF_PATH);
	proxy_addr.port = (uint16)port;
}

/* ---------------- 请求 ---------------- */

static char *system_prompt =
	"You are astracode, a coding assistant running inside Astra, a small RISC-V 64 teaching operating system "
	"(Unix-like, its own kernel, not Linux). You talk to the user in a terminal: be brief, and answer in the user's language. "
	"Use plain text or light Markdown (no tables).\n"
	"Use the tools to look at files, change them and run commands. Do the work instead of telling the user to do it, "
	"and check the result by running it. The user may be asked before files are changed and before commands run. "
	"Prefer edit_file for small changes to existing files; read a file before editing it.\n"
	"About Astra:\n"
	"- Users keep their files in /home; examples are in /home/demo. There is no /tmp.\n"
	"- Commands: ls cat cp mv rm mkdir touch grep head wc echo ps kill free df uname uptime sleep; "
	"gcc python wget ping nslookup. Few options are supported.\n"
	"- gcc is Astra's own small C compiler: gcc hello.c -o hello, then ./hello. It targets riscv64 and supports most of C11, "
	"with a small libc in /usr/include (stdio stdlib string ctype math unistd ...). Add -lm for math. There is no make, no C++, no assembler inline.\n"
	"- python is a small Python 3.10 implementation (python file.py) with a few standard modules in /usr/lib/python.\n"
	"- The shell supports |, <, >, >>, &&, quotes and nothing else: no variables, wildcards, ;, ||, 2> or $(). "
	"A command line is at most 255 bytes.\n"
	"- File names are at most 59 bytes, paths at most 127.\n";

static char *tools_json =
	"[{\"type\":\"function\",\"function\":{\"name\":\"list_dir\",\"description\":\"List a directory: names (directories end with /) and sizes in bytes.\","
	"\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}}},"
	"{\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"description\":\"Read a text file. Long files are cut; continue with start_line.\","
	"\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},"
	"\"start_line\":{\"type\":\"integer\",\"description\":\"first line to return, from 1\"}},\"required\":[\"path\"]}}},"
	"{\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"description\":\"Create a file or replace its whole content. The directory must exist.\","
	"\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"content\":{\"type\":\"string\"}},\"required\":[\"path\",\"content\"]}}},"
	"{\"type\":\"function\",\"function\":{\"name\":\"edit_file\",\"description\":\"Replace old_text with new_text in a file. "
	"old_text must match exactly and occur exactly once; include enough surrounding lines.\","
	"\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"old_text\":{\"type\":\"string\"},\"new_text\":{\"type\":\"string\"}},"
	"\"required\":[\"path\",\"old_text\",\"new_text\"]}}},"
	"{\"type\":\"function\",\"function\":{\"name\":\"run_command\",\"description\":\"Run a shell command line and return its output and exit code. "
	"Standard input is empty, so interactive programs do not work. cd does not carry over to the next call. "
	"Background processes are killed when the command ends.\","
	"\"parameters\":{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"},"
	"\"timeout\":{\"type\":\"integer\",\"description\":\"seconds, default 60, at most 600\"}},\"required\":[\"command\"]}}}]";

/* 在对话记录末尾追加 */
static void msg_raw(char *s, uint32 n)
{
	if (msg_full || msg_len + n > MSG_CAP) {
		msg_full = 1;
		return;
	}
	memmove(msgs + msg_len, s, n);
	msg_len += n;
}

static void msg_put(char *s) { msg_raw(s, strlen(s)); }

static void msg_quoted(char *s, uint32 len)
{
	int n = msg_full ? -1 : json_quote(msgs + msg_len, MSG_CAP - msg_len, s, len);
	if (n < 0)
		msg_full = 1;
	else
		msg_len += n;
}

static int send_all(int fd, char *s, uint32 n)
{
	while (n > 0) {
		int k = (int)sys_write(fd, n > 16384 ? 16384 : n, s);
		if (k <= 0)
			return -1;
		s += k;
		n -= k;
	}
	return 0;
}

static char *net_error(int e)
{
	return e == NET_EREFUSED ? "connection refused" : e == NET_ETIMEDOUT || e == NET_EAGAIN ? "timed out" :
	       e == NET_EUNREACH ? "network is unreachable" : e == NET_ERESET ? "connection reset" : "failed";
}

static char *find(char *s, char *what)
{
	int n = strlen(what);
	for (; *s; s++)
		if (strncmp(s, what, n) == 0)
			return s;
	return NULL;
}

/* 发送全部对话记录, 返回回答的正文 (合法的JSON); 出错或被用户中断返回NULL, 已经显示了原因 */
static char *chat(void)
{
	static char head[16384], quoted[12288], prompt[8192];
	uint64 start = sys_uptime();
	int e, fd;

	/* 请求 = 开头(模型、系统提示) + 对话记录 + 结尾(工具说明) */
	strcpy(prompt, system_prompt);
	strcpy(prompt + strlen(prompt), "- The current directory is ");
	if (sys_getcwd(prompt + strlen(prompt), MAXLEN_STR + 1) < 0)
		return NULL;
	strcpy(head, "{\"model\":");
	uint32 n = strlen(head);
	n += json_quote(head + n, 1024, model, strlen(model));
	/* 思考模式要多花时间和费用, 这里不需要; 这个字段只有DeepSeek认识 */
	strcpy(head + n, find(base_url, "deepseek") ? ",\"thinking\":{\"type\":\"disabled\"}" : "");
	n += strlen(head + n);
	strcpy(head + n, ",\"messages\":[{\"role\":\"system\",\"content\":");
	n += strlen(head + n);
	int q = json_quote(quoted, sizeof(quoted), prompt, strlen(prompt));
	memmove(head + n, quoted, q);
	n += q;
	strcpy(head + n, "},");
	n += 2;
	char *tail1 = "],\"tools\":", *tail2 = "}";
	uint32 total = n + msg_len + strlen(tail1) + strlen(tools_json) + strlen(tail2);

	spinner("Thinking", "esc to interrupt", start);
	fd = sys_socket(SOCK_TCP);
	if (fd < 0) {
		spinner_clear();
		error_line("no network: ", net_error(fd));
		return NULL;
	}
	e = sys_connect(fd, &proxy_addr, 50);
	if (e < 0) {
		sys_close(fd);
		spinner_clear();
		error_line("cannot reach the proxy: ", net_error(e));
		error_line("start it on the host with: make proxy   expected at: ", proxy);
		return NULL;
	}
	fprintf(fd, "POST /chat/completions HTTP/1.0\r\nHost: astracode\r\nContent-Type: application/json\r\n"
		"X-Base-URL: %s\r\nAuthorization: Bearer %s\r\nContent-Length: %d\r\n\r\n", base_url, api_key, total);
	e = send_all(fd, head, n) < 0 || send_all(fd, msgs, msg_len) < 0 || send_all(fd, tail1, strlen(tail1)) < 0 ||
	    send_all(fd, tools_json, strlen(tools_json)) < 0 || send_all(fd, tail2, strlen(tail2)) < 0;

	/* 等待回答: 代理发完就关闭连接。每隔一小会儿看一次有没有按Esc */
	uint32 have = 0;
	char *why = e ? "the proxy closed the connection" : NULL;
	while (why == NULL) {
		if (have == RESP_CAP - 1) {
			why = "the answer is too long";
			break;
		}
		int r = sys_recvfrom(fd, resp + have, RESP_CAP - 1 - have, NULL, 2);
		if (r == 0)
			break;
		if (r > 0)
			have += r;
		else if (r != NET_EAGAIN && r != NET_EINTR)
			why = net_error(r);
		if (r < 0) {
			if (pressed_cancel()) {
				cancelled = 1;
				break;
			}
			spinner("Thinking", "esc to interrupt", start);
		}
	}
	sys_close(fd);
	spinner_clear();
	if (cancelled)
		return NULL;
	resp[have] = 0;
	char *body = find(resp, "\r\n\r\n"), *status = strchr(resp, ' ');
	if (why == NULL && (strncmp(resp, "HTTP/", 5) != 0 || body == NULL || status == NULL || status > body))
		why = "this is not an HTTP proxy";
	if (why) {
		error_line("request failed: ", why);
		return NULL;
	}
	body += 4;
	int code = atoi(status + 1);
	if (!json_valid(body)) {
		char *nl = strchr(status, '\r');
		*nl = 0;
		error_line("the answer is not valid JSON, status", status);
		return NULL;
	}
	if (code != 200) {
		/* 服务的错误说明, 例如密钥不对、余额不足 */
		char *err = json_get(body, "error"), *m = json_get(err, "message");
		if (json_str(m ? m : err, text_a, TEXT_CAP) < 0)
			strcpy(text_a, "no details");
		put(RED "  └ the service answered ");
		put_int(code);
		put(":" RESET "\r\n");
		put_lines(text_a, strlen(text_a), "    ", RED, 10, 1);
		flush();
		return NULL;
	}
	char *used = json_get(json_get(body, "usage"), "total_tokens");
	if (used)
		tokens = atoi(used);
	return body;
}

/* ---------------- 工具 ---------------- */

static char result[RESULT_CAP + 512]; // 交给AI的结果
static uint32 result_len;

static void res_bytes(char *s, uint32 n)
{
	if (n > sizeof(result) - result_len)
		n = sizeof(result) - result_len;
	memmove(result + result_len, s, n);
	result_len += n;
}

static void res(char *s) { res_bytes(s, strlen(s)); }

static void res_int(int n)
{
	char buf[12];
	int i = sizeof(buf);
	uint32 u = n < 0 ? -(uint32)n : (uint32)n;
	do
		buf[--i] = '0' + u % 10;
	while ((u /= 10) > 0);
	if (n < 0)
		buf[--i] = '-';
	res_bytes(buf + i, sizeof(buf) - i);
}

/* 失败: 告诉AI, 也显示给用户 */
static void fail(char *why)
{
	res("error: ");
	res(why);
	error_line(why, "");
}

static void note(char *s)
{
	put(DIM "  └ ");
	put(s);
	put(RESET "\r\n");
	flush();
}

/* 参数中的路径; 检查长度: 内核会截断过长的名字, 可能落到另一个文件上 */
static int arg_path(char *path)
{
	if (json_str(json_get(args, "path"), path, MAXLEN_STR + 5) <= 0 || strlen(path) > MAXLEN_STR) {
		fail("missing path, or it is longer than 127 bytes");
		return 0;
	}
	for (int i = 0, n = 0; path[i]; i++) {
		n = path[i] == '/' ? 0 : n + 1;
		if (n >= MAXLEN_FILENAME) {
			fail("a file name is longer than 59 bytes");
			return 0;
		}
	}
	return 1;
}

static void title(char *name, char *arg)
{
	put(GREEN "● " RESET BOLD);
	put(name);
	put(RESET " ");
	/* 参数里可能有控制字符, 逐个检查 */
	for (int i = 0, n, w, len = strlen(arg), col = 2 + strlen(name) + 1; i < len; i += n, col += w) {
		int ok = printable(arg + i, len - i, &n, &w);
		if (col + w > cols) {
			put("\r\n  ");
			col = 2;
		}
		put_char(arg + i, n, ok);
	}
	put("\r\n");
	flush();
}

/* 用户是否同意; Esc表示不同意并且停下这一轮。more: 还有没显示的内容, 按v时返回2 */
static int allow(char *what, int more)
{
	int answer = -1;
	if (auto_mode) { // 不询问, 但是动手之前看一眼用户有没有按Esc
		cancelled = pressed_cancel();
		answer = !cancelled;
		goto done;
	}
	while (sys_cons_wait(0) > 0 && getch() >= 0) // 询问之前按下的键不算
		;
	put(ORANGE "  ");
	put(what);
	put(RESET " " BOLD "y" RESET " yes  " BOLD "n" RESET " no  " BOLD "esc" RESET " stop");
	if (more)
		put("  " BOLD "v" RESET " view all");
	put(" ");
	flush();
	while (answer < 0) {
		int c = getkey();
		if (resized)
			query_size();
		/* 命令运行时终端是行模式, 那时按下的键现在才和这个键一起到达: 只认最后一个 */
		if (sys_cons_wait(0) > 0)
			continue;
		if (c == 'y' || c == 'Y')
			answer = 1;
		else if (c == 'n' || c == 'N')
			answer = 0;
		else if (c == 'v' && more)
			answer = 2;
		else if (c == KEY_ESC || c == 3 || c == 4 || c == KEY_EOF) {
			answer = 0;
			cancelled = 1;
		}
	}
	put("\r\033[K");
	flush();
done:
	if (answer == 0) {
		note(cancelled ? "stopped" : "declined");
		res(cancelled ? "The user declined and stopped here." : "The user declined this. Ask what they want instead, or try another way.");
	}
	return answer;
}

/* 打开一个已有的普通文件并得到大小, 失败返回-1 */
static int open_data(char *path, uint32 *size)
{
	file_stat_t st;
	int fd = (int)sys_open(path, OPEN_READ);
	if (fd < 0) {
		fail("no such file");
		return -1;
	}
	if (sys_fstat(fd, &st) != 0 || st.type != TYPE_DATA) {
		sys_close(fd);
		fail("this is not a regular file");
		return -1;
	}
	*size = st.size;
	return fd;
}

static void tool_list(void)
{
	char path[MAXLEN_STR + 6], full[MAXLEN_STR + MAXLEN_FILENAME + 2];
	file_stat_t st;
	if (!arg_path(path))
		return;
	title("list_dir", path);
	int fd = (int)sys_open(path, OPEN_READ), count = 0;
	if (fd < 0 || sys_fstat(fd, &st) != 0 || st.type != TYPE_DIR) {
		if (fd >= 0)
			sys_close(fd);
		fail("no such directory");
		return;
	}
	dentry_t *de = (dentry_t *)file_buf;
	int bytes = (int)sys_get_dentries(fd, de, st.size < TEXT_CAP ? st.size : TEXT_CAP);
	sys_close(fd);
	for (int i = 0; i < bytes / (int)sizeof(dentry_t); i++) {
		if (strcmp(de[i].name, ".") == 0 || strcmp(de[i].name, "..") == 0)
			continue;
		if (result_len > RESULT_CAP - 100) {
			res("... (more entries are not shown)\n");
			break;
		}
		count++;
		res(de[i].name);
		strcpy(full, path);
		strcpy(full + strlen(full), "/");
		strcpy(full + strlen(full), de[i].name);
		if (strlen(full) <= MAXLEN_STR && (fd = (int)sys_open(full, OPEN_READ)) >= 0) {
			if (sys_fstat(fd, &st) == 0) {
				if (st.type == TYPE_DIR)
					res("/");
				else {
					res("  ");
					res_int((int)st.size);
				}
			}
			sys_close(fd);
		}
		res("\n");
	}
	if (count == 0)
		res("(empty directory)");
	put(DIM "  └ ");
	put_int(count);
	put(" entries" RESET "\r\n");
}

static void tool_read(void)
{
	char path[MAXLEN_STR + 6];
	uint32 size;
	if (!arg_path(path))
		return;
	title("read_file", path);
	char *p = json_get(args, "start_line");
	int first = p ? atoi(p) : 1, line = 1, shown = 0, cut = 0, n;
	int fd = open_data(path, &size);
	if (fd < 0)
		return;
	while (!cut && (n = (int)sys_read(fd, 4096, file_buf)) > 0)
		for (int i = 0; i < n; i++) {
			char c = file_buf[i];
			if (c == 0) {
				sys_close(fd);
				result_len = 0;
				fail("this is a binary file");
				return;
			}
			if (line >= first) {
				if (result_len >= RESULT_CAP) {
					cut = 1;
					break;
				}
				result[result_len++] = c;
				if (c == '\n')
					shown++;
			}
			if (c == '\n')
				line++;
		}
	sys_close(fd);
	if (result_len > 0 && result[result_len - 1] != '\n')
		shown++;
	if (cut) {
		res("\n... (cut here, continue with start_line ");
		res_int(line);
		res(")");
	} else if (result_len == 0)
		res(size == 0 ? "(empty file)" : "(start_line is after the end of the file)");
	put(DIM "  └ ");
	put_int(shown);
	put(shown == 1 ? " line" : " lines");
	put(cut ? ", cut" RESET "\r\n" : RESET "\r\n");
}

/* 按顺序把几段内容写成文件 */
static void save(char *path, char *s[], uint32 n[], int parts)
{
	int fd = (int)sys_open(path, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC), ok = 1;
	if (fd < 0) {
		fail("cannot write this file (does the directory exist?)");
		return;
	}
	for (int i = 0; i < parts && ok; i++)
		ok = n[i] == 0 || sys_write(fd, n[i], s[i]) == n[i];
	sys_close(fd);
	if (!ok) {
		fail("writing failed, the file is incomplete (is the disk full?)");
		return;
	}
	res("ok");
	note("saved");
}

static void tool_write(void)
{
	char path[MAXLEN_STR + 6];
	file_stat_t st;
	if (!arg_path(path))
		return;
	title("write_file", path);
	int len = json_str(json_get(args, "content"), text_a, TEXT_CAP), exists = 0;
	if (len < 0) {
		fail(len == -1 ? "missing content" : "the content is too long");
		return;
	}
	int fd = (int)sys_open(path, OPEN_READ);
	if (fd >= 0) {
		exists = 1;
		int bad = sys_fstat(fd, &st) != 0 || st.type != TYPE_DATA;
		sys_close(fd);
		if (bad) {
			fail("this is not a regular file");
			return;
		}
	}
	int answer = 2, max = 20;
	while (answer == 2) {
		int left = put_lines(text_a, len, "    + ", GREEN, max, 1);
		put_more(left);
		answer = allow(exists ? "Overwrite this file?" : "Create this file?", left > 0);
		max = 1 << 30;
	}
	if (answer)
		save(path, &text_a, (uint32 *)&len, 1);
}

static void tool_edit(void)
{
	char path[MAXLEN_STR + 6];
	uint32 size;
	if (!arg_path(path))
		return;
	title("edit_file", path);
	int old_len = json_str(json_get(args, "old_text"), text_a, TEXT_CAP);
	int new_len = json_str(json_get(args, "new_text"), text_b, TEXT_CAP);
	if (old_len <= 0 || new_len < 0) {
		fail("old_text and new_text are required, and old_text cannot be empty");
		return;
	}
	int fd = open_data(path, &size);
	if (fd < 0)
		return;
	int n = size < TEXT_CAP ? (int)sys_read(fd, size, file_buf) : -1;
	sys_close(fd);
	if (n != (int)size) {
		fail("the file is too large to edit");
		return;
	}
	int at = -1, count = 0;
	for (int i = 0; i + old_len <= n; i++) {
		int k = 0;
		while (k < old_len && file_buf[i + k] == text_a[k])
			k++;
		if (k == old_len) {
			at = i;
			count++;
		}
	}
	if (count != 1) {
		fail(count == 0 ? "old_text was not found in the file" : "old_text occurs more than once, include more surrounding lines");
		return;
	}
	int answer = 2, max = 20;
	while (answer == 2) {
		int left = put_lines(text_a, old_len, "    - ", RED, max, 1);
		put_more(left);
		int left2 = new_len ? put_lines(text_b, new_len, "    + ", GREEN, max, 1) : 0;
		put_more(left2);
		answer = allow("Make this change?", left + left2 > 0);
		max = 1 << 30;
	}
	if (answer) {
		char *s[] = {file_buf, text_b, file_buf + at + old_len};
		uint32 len[] = {at, new_len, n - at - old_len};
		save(path, s, len, 3);
	}
}

/* 建立一个没有名字的临时文件: 打开后立即删除, 关闭时自动归还磁盘空间。得到写和读两个描述符 */
static int temp_file(int *w, int *r)
{
	char *name = "/home/.astracode.tmp";
	sys_unlink(name);
	*w = (int)sys_open(name, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	*r = (int)sys_open(name, OPEN_READ);
	sys_unlink(name);
	return *w >= 0 && *r >= 0;
}

static void tool_run(void)
{
	int len = json_str(json_get(args, "command"), text_a, TEXT_CAP);
	if (len <= 0 || len > 4000) {
		fail("missing command, or it is too long");
		return;
	}
	char *p = json_get(args, "timeout");
	int limit = p ? atoi(p) : CMD_TIMEOUT;
	limit = limit < 1 ? CMD_TIMEOUT : limit > 600 ? 600 : limit;
	title("run_command", "");
	put_lines(text_a, len, "    $ ", BOLD, 1 << 30, 1); // 要用户同意的命令必须完整显示
	if (!allow("Run this command?", 0))
		return;

	/* 命令和输出都放在临时文件里: 不用管道就不必同时读写, 可以定时检查时限和输出量 */
	int in_w = -1, in_r = -1, out_w = -1, out_r = -1;
	int ok = temp_file(&in_w, &in_r) && temp_file(&out_w, &out_r) && sys_write(in_w, len, text_a) == (uint32)len;
	int pid = -1;
	if (ok) {
		sys_consmode(0);
		pid = (int)sys_fork();
	}
	if (pid == 0) {
		/* 命令自成一个进程组并放到前台: Ctrl-C只中断它, 超时可以整组结束 */
		sys_setpgid(0, 0);
		sys_tcsetpgrp((int)sys_getpid());
		signal(SIGTSTP, SIG_IGN); // 没有任务表可以恢复它, 不允许Ctrl-Z
		sys_dup2(in_r, STDIN);
		sys_dup2(out_w, STDOUT);
		sys_dup2(out_w, STDERR);
		sys_close(in_w);
		sys_close(in_r);
		sys_close(out_w);
		sys_close(out_r);
		char *argv[] = {"sh", "-s", NULL};
		sys_exec("/bin/sh", argv);
		sys_exit(127);
	}
	char *killed = NULL;
	uint32 status = 0;
	file_stat_t st = {0};
	if (pid > 0) {
		uint64 start = sys_uptime();
		sys_setpgid(pid, pid);
		sys_tcsetpgrp(pid);
		while (sys_waitpid(pid, &status, WAIT_NOHANG) == 0) {
			if (sys_uptime() - start > (uint64)limit * 10)
				killed = "timed out";
			else if (sys_fstat(out_r, &st) == 0 && st.size > CMD_OUT_MAX)
				killed = "too much output";
			if (killed) {
				sys_kill(-pid, SIGKILL);
				sys_waitpid(pid, &status, 0);
				break;
			}
			spinner("Running", "ctrl-c to interrupt", start);
			sys_sleep(1);
		}
		sys_kill(-pid, SIGKILL); // 留在后台的进程
		sys_tcsetpgrp((int)sys_getpid());
		sys_consmode(1);
		spinner_clear();
		sys_fstat(out_r, &st);
	} else if (ok)
		sys_consmode(1);
	if (pid > 0) {
		/* 输出太长时保留开头和结尾 */
		uint32 half = RESULT_CAP / 2;
		int n = (int)sys_read(out_r, st.size > RESULT_CAP ? half : st.size, file_buf);
		res_bytes(file_buf, n > 0 ? n : 0);
		if (st.size > RESULT_CAP) {
			res("\n... (");
			res_int((int)(st.size - 2 * half));
			res(" bytes omitted) ...\n");
			sys_lseek(out_r, st.size - half, LSEEK_SET);
			n = (int)sys_read(out_r, half, file_buf);
			res_bytes(file_buf, n > 0 ? n : 0);
		}
		if (result_len > 0)
			put_more(put_lines(result, result_len, "    ", DIM, 12, 0));
		put(DIM "  └ ");
		if (status == 128 + SIGINT) {
			killed = "interrupted by the user";
			cancelled = 1;
		}
		if (result_len > 0 && result[result_len - 1] != '\n')
			res("\n");
		res("[");
		if (killed) {
			put(killed);
			res(killed);
		} else {
			put("exit code ");
			put_int((int)status);
			res("exit code ");
			res_int((int)status);
		}
		res("]");
		put(RESET "\r\n");
	} else
		fail("cannot start the command");
	int fds[] = {in_w, in_r, out_w, out_r};
	for (int i = 0; i < 4; i++)
		if (fds[i] >= 0)
			sys_close(fds[i]);
}

static void run_tool(char *function)
{
	static struct { char *name; void (*run)(void); } tools[] = {
		{"list_dir", tool_list}, {"read_file", tool_read}, {"write_file", tool_write},
		{"edit_file", tool_edit}, {"run_command", tool_run}};
	char name[80];
	if (json_str(json_get(function, "name"), name, sizeof(name)) < 0)
		name[0] = 0;
	/* 参数是一个字符串, 内容又是JSON; 模型有可能写错 */
	if (json_str(json_get(function, "arguments"), args, TEXT_CAP) < 0 || !json_valid(args)) {
		title("tool call", name);
		fail("the arguments are not valid JSON, or too long");
		return;
	}
	for (uint32 i = 0; i < sizeof(tools) / sizeof(tools[0]); i++)
		if (strcmp(name, tools[i].name) == 0) {
			tools[i].run();
			return;
		}
	title("tool call", name);
	fail("unknown tool");
}

/* ---------------- 对话 ---------------- */

static void turn(void)
{
	uint32 mark = msg_len;
	cancelled = 0;
	if (msg_full || msg_len > MSG_CAP - MSG_RESERVE) {
		error_line("the conversation is too long, use /clear to start again", "");
		put("\r\n");
		return;
	}
	msg_put(msg_len ? ",{\"role\":\"user\",\"content\":" : "{\"role\":\"user\",\"content\":");
	msg_quoted(input, in_len);
	msg_put("}");

	for (int step = 0; !cancelled; step++) {
		if (step == MAX_STEPS) {
			error_line("stopped after many steps, say \"continue\" to go on", "");
			break;
		}
		if (msg_full) {
			error_line("the conversation is too long, use /clear to start again", "");
			break;
		}
		char *body = chat();
		if (body == NULL) {
			if (step == 0)
				msg_len = mark; // 这个问题没有得到回答: 从记录里去掉, 可以重新问 (按上键)
			break;
		}
		char *choice = json_item(json_get(body, "choices"), 0), *message = json_get(choice, "message");
		if (message == NULL || *message != '{') {
			error_line("the answer has no message", "");
			if (step == 0)
				msg_len = mark;
			break;
		}
		/* 回答原样追加, 其中可能有服务要求带回去的字段 */
		msg_put(",");
		msg_raw(message, json_end(message) - message);
		char *calls = json_get(message, "tool_calls"), *call;
		int n = json_str(json_get(message, "content"), text_a, TEXT_CAP);
		if (n > 0)
			put_answer(text_a);
		else if (json_item(calls, 0) == NULL)
			error_line("(empty answer)", "");
		if (json_str(json_get(choice, "finish_reason"), text_a, TEXT_CAP) > 0 && strcmp(text_a, "length") == 0)
			error_line("the answer was cut: it reached the length limit", "");
		if (json_item(calls, 0) == NULL)
			return;
		/* 每个调用都必须有一个对应的结果, 中断之后的也不能省略, 否则服务会拒绝后面的请求 */
		for (int i = 0; (call = json_item(calls, i)) != NULL; i++) {
			char *id = json_get(call, "id");
			result_len = 0;
			if (cancelled)
				res("The user stopped before this ran.");
			else {
				run_tool(json_get(call, "function"));
				put("\r\n");
				flush();
			}
			msg_put(",{\"role\":\"tool\",\"tool_call_id\":");
			if (id)
				msg_raw(id, json_end(id) - id);
			else
				msg_put("\"\"");
			msg_put(",\"content\":");
			msg_quoted(result, result_len);
			msg_put("}");
		}
	}
	if (cancelled)
		note("interrupted");
	put("\r\n");
	flush();
}

static void banner(void)
{
	char cwd[MAXLEN_STR + 1];
	if (sys_getcwd(cwd, sizeof(cwd)) < 0)
		strcpy(cwd, "?");
	put("\r\n" ORANGE " ✻ " RESET BOLD "astracode" RESET DIM "  coding assistant for Astra" RESET "\r\n\r\n" DIM "   model  ");
	put(model);
	put("\r\n   cwd    ");
	put(cwd);
	put("\r\n   /help for help, Ctrl-D to exit" RESET "\r\n\r\n");
	flush();
}

static void help(void)
{
	put("  Ask in any language, for example: write a program that prints primes, and run it\r\n\r\n"
	    "  /clear     forget the conversation and start again\r\n"
	    "  /mode      show the mode; /mode ask, /mode auto change it\r\n"
	    "  /exit      exit (or Ctrl-D)\r\n"
	    "  Esc        interrupt the answer; Ctrl-C interrupts a running command\r\n"
	    "  Up, Down   earlier questions\r\n\r\n"
	    "  ask mode:  files are changed and commands run only after you press y\r\n"
	    "  auto mode: they are shown and done at once, without asking\r\n\r\n"
	    "  What you type and what the assistant reads is sent to the service in\r\n"
	    "  " CONF_PATH ".\r\n\r\n");
	flush();
}

/* /mode [ask|auto]: 每次启动都是ask, 不保存 */
static void set_mode(char *arg)
{
	while (*arg == ' ')
		arg++;
	if (strcmp(arg, "auto") == 0)
		auto_mode = 1;
	else if (strcmp(arg, "ask") == 0)
		auto_mode = 0;
	else if (*arg) {
		error_line("usage: /mode ask  or  /mode auto", "");
		put("\r\n");
		return;
	}
	note(auto_mode ? "auto mode: files are changed and commands run without asking, Esc stops"
	               : "ask mode: press y before each change and command");
	put("\r\n");
	flush();
}

void main(int argc, char *argv[])
{
	if (argc > 1) {
		fprintf(STDERR, "usage: astracode\n");
		sys_exit(2);
	}
	load_conf();
	char *heap = (char *)sys_brk(0);
	if (sys_brk((uint64)heap + MSG_CAP + RESP_CAP + 4 * TEXT_CAP) == (uint64)-1)
		die("out of memory", "");
	msgs = heap;
	resp = msgs + MSG_CAP;
	args = resp + RESP_CAP;
	text_a = args + TEXT_CAP;
	text_b = text_a + TEXT_CAP;
	file_buf = text_b + TEXT_CAP;

	/* 自成一个进程组: 命令结束后要把终端的前台收回来 */
	sys_setpgid(0, 0);
	sys_tcsetpgrp((int)sys_getpid());
	signal(SIGWINCH, on_resize);
	sys_consmode(1);
	query_size();
	banner();
	while (read_input()) {
		if (strcmp(input, "/clear") == 0) {
			msg_len = 0;
			msg_full = 0;
			tokens = 0;
			put("\033[H\033[2J\033[3J");
			banner();
		} else if (strncmp(input, "/mode", 5) == 0 && (input[5] == 0 || input[5] == ' '))
			set_mode(input + 5);
		else if (strcmp(input, "/help") == 0)
			help();
		else if (strcmp(input, "/exit") == 0)
			break;
		else if (input[0] == '/' && strchr(input, ' ') == NULL && strchr(input + 1, '/') == NULL) {
			error_line("unknown command, see /help", "");
			put("\r\n");
		} else
			turn();
	}
	sys_consmode(0);
	fprintf(STDOUT, "Bye!\n");
	sys_exit(0);
}
