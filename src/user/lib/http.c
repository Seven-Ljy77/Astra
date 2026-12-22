/*
 * 来源: 本项目原创，拓展十五（网络）、拓展十七（浏览器编辑器）。GPL v2。
 * 参考: 协议依据 RFC 1945 (HTTP/1.0)。
 */
/* 网页服务器的公用部分: 解析请求、发送回答、编译并运行程序; 说明见http.h */
#include "http.h"

char http_buf[HTTP_BUF], http_method[16], http_url[512];
int http_conn;

static char page[4096];          // 回答的输出缓冲: 攒够一页再发送
static uint32 page_len;
static char *headers;            // 头部的第一行
static char body_start[HTTP_BUF];    // 随头部一起收到的正文
static uint32 body_have, body_off;   // 其中的字节数, 已经取走的字节数
static int body_left;            // 还没有交给调用者的正文长度

/* 同时最多运行RUN_MAX个程序: 管道里放着这么多个字节, 运行前取走一个, 结束后放回 */
#define RUN_MAX 2
static uint32 gate[2];

void http_close_all(void)
{
	sys_close(gate[0]);
	sys_close(gate[1]);
	sys_close(http_conn);
}

void http_flush(void)
{
	if (page_len > 0 && sys_write(http_conn, page_len, page) != page_len)
		sys_exit(1); // 对方已经离开
	page_len = 0;
}

static void put_char(char c)
{
	page[page_len++] = c;
	if (page_len == sizeof(page))
		http_flush();
}

void put(char *s)
{
	while (*s)
		put_char(*s++);
}

void put_uint(uint32 n)
{
	char s[12];
	int i = sizeof(s) - 1;
	s[i] = 0;
	do
		s[--i] = '0' + n % 10;
	while (n /= 10);
	put(s + i);
}

void put_json(char *s)
{
	put_char('"');
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			put_char('\\');
		put_char((uint8)*s < ' ' ? '?' : *s);
	}
	put_char('"');
}

void put_header(char *status, char *type)
{
	put("HTTP/1.0 ");
	put(status);
	put("\r\nServer: Astra-httpd\r\nConnection: close\r\nContent-Type: ");
	put(type);
	put("\r\n");
}

/* 发完之后先只关闭发送方向, 等对方也关闭: 如果还有没读的请求内容就直接关闭, 对方会收到中断, 可能丢掉回答 */
void http_finish(void)
{
	http_flush();
	sys_shutdown(http_conn);
	while (sys_recvfrom(http_conn, http_buf, sizeof(http_buf), NULL, 20) > 0)
		;
	sys_exit(0);
}

void http_error(char *status)
{
	put_header(status, "text/plain");
	put("\r\n");
	put(status);
	put("\n");
	http_finish();
}

void http_send_file(int fd, uint32 size)
{
	int n;
	http_flush();
	while (size > 0 && (n = (int)sys_read(fd, sizeof(http_buf), http_buf)) > 0) {
		if ((uint32)n > size)
			n = size;
		if (sys_write(http_conn, n, http_buf) != (uint32)n)
			sys_exit(1);
		size -= n;
	}
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

char *http_header(char *name)
{
	static char value[256];
	for (char *p = headers; p != NULL && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
		int i = 0, n = 0;
		while (name[i] && lower(p[i]) == lower(name[i]))
			i++;
		if (name[i] || p[i] != ':')
			continue;
		for (p += i + 1; *p == ' ' || *p == '\t'; p++)
			;
		while (*p && *p != '\r' && *p != '\n' && n < (int)sizeof(value) - 1)
			value[n++] = *p++;
		value[n] = 0;
		return value;
	}
	return NULL;
}

int http_body_length(void)
{
	char *s = http_header("Content-Length");
	int n = 0;
	if (s == NULL || *s == 0)
		return -1;
	for (; *s; s++) {
		if (*s < '0' || *s > '9' || n > 100000000)
			return -1;
		n = n * 10 + (*s - '0');
	}
	return n;
}

int http_body_read(void *dst, uint32 len)
{
	int n;
	if (body_left <= 0)
		return 0;
	if (len > (uint32)body_left)
		len = body_left;
	if (body_off < body_have) {
		n = len < body_have - body_off ? len : body_have - body_off;
		memmove(dst, body_start + body_off, n);
		body_off += n;
	} else {
		n = sys_recvfrom(http_conn, dst, len, NULL, 100);
		if (n <= 0)
			return -1;
	}
	body_left -= n;
	return n;
}

/* 解码%XX, 去掉?后面的部分; 不合法返回0 */
static int decode(char *d, char *s, uint32 size)
{
	char *end = d + size - 1;
	for (; *s && *s != '?'; s++) {
		int c = *s;
		if (c == '%') {
			c = 0;
			for (int i = 0; i < 2; i++) {
				char h = *++s;
				int v = h >= '0' && h <= '9' ? h - '0' : lower(h) >= 'a' && lower(h) <= 'f' ? lower(h) - 'a' + 10 : -1;
				if (v < 0)
					return 0;
				c = c << 4 | v;
			}
			if (c == 0)
				return 0;
		}
		if (d == end)
			return 0;
		*d++ = (char)c;
	}
	*d = 0;
	return 1;
}

/* 读请求直到空行; 一个只连接不说话的客户最多占用10秒 */
static void read_request(void)
{
	uint32 have = 0, scan = 0;
	char *body = NULL;
	uint64 end = sys_uptime() + 100;
	while (body == NULL) {
		if (have == sizeof(http_buf) - 1)
			http_error("400 Bad Request");
		uint64 now = sys_uptime();
		int n = now < end ? sys_recvfrom(http_conn, http_buf + have, sizeof(http_buf) - 1 - have, NULL, (uint32)(end - now)) : 0;
		if (n <= 0)
			sys_exit(1);
		have += n;
		for (; scan < have && body == NULL; scan++) {
			if (http_buf[scan] != '\n')
				continue;
			if (scan + 1 < have && http_buf[scan + 1] == '\n')
				body = http_buf + scan + 2;
			else if (scan + 2 < have && http_buf[scan + 1] == '\r' && http_buf[scan + 2] == '\n')
				body = http_buf + scan + 3;
			else if (scan + 2 >= have)
				break; // 空行可能还没有收完整
		}
	}
	body_have = http_buf + have - body;
	memmove(body_start, body, body_have);
	*body = 0;
	char *line = strchr(http_buf, '\n');
	headers = line + 1;
	*line = 0;
	char *url = strchr(http_buf, ' '), *stop = url ? strchr(url + 1, ' ') : NULL;
	if (url == NULL || stop == NULL || url - http_buf >= (int)sizeof(http_method))
		http_error("400 Bad Request");
	*url++ = 0;
	*stop = 0;
	strcpy(http_method, http_buf);
	if (!decode(http_url, url, sizeof(http_url)))
		http_error("400 Bad Request");
	body_left = http_body_length();
}

void http_server(char *name, int port, void (*handler)(netaddr_t *from))
{
	if (sys_pipe(gate) != 0 || sys_write(gate[1], RUN_MAX, "..") != RUN_MAX) {
		fprintf(STDERR, "%s: cannot create a pipe\n", name);
		sys_exit(1);
	}
	int l = sys_socket(SOCK_TCP);
	if (l < 0 || sys_bind(l, port) < 0 || sys_listen(l, 8) < 0) {
		fprintf(STDERR, "%s: cannot listen on port %d\n", name, port);
		sys_exit(1);
	}
	fprintf(STDOUT, "%s: listening on port %d\n", name, port);
	while (1) {
		while (sys_waitpid(-1, NULL, WAIT_NOHANG) > 0)
			;
		netaddr_t from;
		http_conn = sys_accept(l, &from, 10); // 定期醒来回收子进程
		if (http_conn == NET_EAGAIN || http_conn == NET_EINTR)
			continue;
		if (http_conn < 0) {
			sys_sleep(1); // 资源暂时用完了
			continue;
		}
		int pid = (int)sys_fork();
		if (pid == 0) {
			sys_close(l);
			read_request();
			handler(&from);
			http_finish();
		}
		if (pid < 0)
			sys_waitpid(-1, NULL, 0);
		sys_close(http_conn);
	}
}

/* ---- 编译并运行 ---- */

static uint32 now_ms(void) { return (uint32)(rdtime() / 10000); }

void http_temp_name(char *dst, char *suffix)
{
	int pid = (int)sys_getpid();
	strcpy(dst, "/.http-");
	dst += strlen(dst);
	for (int k = 1000000; k > 0; k /= 10)
		*dst++ = (char)('0' + pid / k % 10);
	strcpy(dst, suffix);
}

int http_source_type(char *path)
{
	int n = strlen(path);
	if (n > 3 && strcmp(path + n - 3, ".py") == 0)
		return PYTHON_SOURCE;
	return n > 2 && strcmp(path + n - 2, ".c") == 0 ? C_SOURCE : 0;
}

/* 等到浏览器断开连接或者时间用完 (运行期间浏览器不会再发来有用的内容) */
static void watch(uint32 ticks)
{
	uint64 now, end = sys_uptime() + ticks;
	char c[64];
	while ((now = sys_uptime()) < end) {
		int n = sys_recvfrom(http_conn, c, sizeof(c), NULL, (uint32)(end - now));
		if (n <= 0 && n != NET_EAGAIN && n != NET_EINTR)
			return;
	}
}

/*
 * 运行一个程序, 把它的输出边读边发给浏览器; 返回退出码, 超时或输出太多返回-1
 * 程序在自己的进程组里, 这样能连同它创建的子进程一起终止;
 * 读管道不能设置超时, 所以另有一个进程负责计时 (也在自己的组里: 服务器被终止时它仍然会结束这个程序)
 */
static int run(char *path, char **args, char *input, uint32 ticks, uint32 output)
{
	uint32 fds[2], code = 0, sent = 0;
	if (sys_pipe(fds) != 0)
		return 127;
	int pid = (int)sys_fork();
	if (pid == 0) {
		uint32 in[2];
		sys_setpgid(0, 0);
		sys_dup2(fds[1], STDOUT);
		sys_dup2(fds[1], STDERR);
		sys_close(fds[0]);
		sys_close(fds[1]);
		sys_close(gate[0]);
		sys_close(gate[1]);
		sys_close(http_conn);
		if (input != NULL) {
			in[0] = sys_open(input, OPEN_READ);
			if (in[0] == (uint32)-1)
				sys_exit(127);
			sys_dup2(in[0], STDIN);
			sys_close(in[0]);
		} else if (sys_pipe(in) == 0) { // 标准输入立即结束, 不与shell争抢键盘
			sys_dup2(in[0], STDIN);
			sys_close(in[0]);
			sys_close(in[1]);
		}
		sys_exec(path, args);
		sys_exit(127);
	}
	sys_close(fds[1]);
	if (pid < 0) {
		sys_close(fds[0]);
		return 127;
	}
	sys_setpgid(pid, pid); // 父子都设置: 不论谁先运行, 下面终止进程组时它已经建立
	int timer = (int)sys_fork();
	if (timer == 0) {
		sys_setpgid(0, 0);
		sys_close(fds[0]);
		sys_close(gate[0]);
		sys_close(gate[1]);
		watch(ticks);
		sys_kill(-pid, SIGKILL);
		sys_exit(0);
	}
	uint64 start = sys_uptime();
	int n, ok = timer > 0; // 没有计时的进程就不运行
	while (ok && (n = (int)sys_read(fds[0], sizeof(http_buf), http_buf)) > 0) {
		sent += n;
		ok = sent <= output && sys_write(http_conn, n, http_buf) == (uint32)n; // 写失败: 浏览器已经离开
	}
	if (!ok)
		sys_kill(-pid, SIGKILL);
	sys_close(fds[0]);
	sys_waitpid(pid, &code, 0);
	if (timer > 0) {
		sys_kill(timer, SIGKILL);
		sys_waitpid(timer, NULL, 0);
	}
	return !ok || (code == 128 + SIGKILL && sys_uptime() - start >= ticks) ? -1 : (int)code;
}

void http_run_source(char *src, char **args, char *lib, char *input, uint32 ticks, uint32 output)
{
	char out[32], token;
	int code = 0, python = http_source_type(src) == PYTHON_SOURCE;
	if (sys_read(gate[0], 1, &token) != 1)
		http_error("503 Service Unavailable");
	put_header("200 OK", "text/plain; charset=utf-8");
	put("Cache-Control: no-store\r\n\r\n");
	http_flush();
	uint32 t0 = now_ms(), t1 = t0;
	if (python) {
		char *py[ELF_MAXARGS + 1] = {"/usr/bin/python", src};
		for (int i = 1; args[i] != NULL && i + 1 < ELF_MAXARGS; i++)
			py[i + 1] = args[i];
		code = run(py[0], py, input, ticks, output);
	} else {
		http_temp_name(out, "");
		char *cc[] = {"/usr/bin/gcc", src, "-o", out, lib, NULL};
		code = run(cc[0], cc, NULL, ticks, output);
		t1 = now_ms();
		if (code == 0)
			code = run(out, args, input, ticks, output);
		sys_unlink(out);
	}
	uint32 t2 = now_ms();
	if (input != NULL)
		sys_unlink(input);
	sys_write(gate[1], 1, &token); // 先归还, 下面发送失败时进程会直接退出

	/* 最后一行是总结 */
	put("\n[");
	if (!python) {
		put("compile ");
		put_uint(t1 - t0);
		put(" ms, ");
	}
	put("run ");
	put_uint(t2 - t1);
	put(" ms, ");
	if (code < 0)
		put("stopped: too slow or too much output");
	else {
		put("exit ");
		put_uint((uint32)code);
	}
	put("]\n");
	http_finish();
}
