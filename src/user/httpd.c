/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 协议依据 RFC 1945 (HTTP/1.0)。
 */
/*
 * httpd: 一个小的网页服务器, 提供目录里的文件
 *   httpd [-p 端口] [目录]      默认端口80, 当前目录; 用 & 放到后台运行
 * 目录里有index.html时返回它, 否则列出目录的内容。
 * 每个连接fork一个子进程处理, 一个慢的客户不会挡住其他人。每个连接只回答一个请求 (HTTP/1.0)。
 * 用 make run FWD=8080 启动时, 宿主机的浏览器可以打开 http://localhost:8080/
 */
#include "help.h"

static char buf[4096], path[512];

/* 内存中的输出缓冲: 头部和目录列表攒够一页再发送 */
static char page[4096];
static uint32 page_len;
static int conn;

static void flush(void)
{
	if (page_len > 0 && sys_write(conn, page_len, page) != page_len)
		sys_exit(1); // 对方已经离开
	page_len = 0;
}

static void put(char *s)
{
	for (; *s; s++) {
		page[page_len++] = *s;
		if (page_len == sizeof(page))
			flush();
	}
}

static void put_uint(uint32 n)
{
	char s[12];
	int i = sizeof(s) - 1;
	s[i] = 0;
	do
		s[--i] = '0' + n % 10;
	while (n /= 10);
	put(s + i);
}

/* 文件名放进网页之前要转义 */
static void put_html(char *s)
{
	for (; *s; s++) {
		char c[2] = {*s, 0};
		put(*s == '<' ? "&lt;" : *s == '>' ? "&gt;" : *s == '&' ? "&amp;" : *s == '"' ? "&quot;" : c);
	}
}

static void put_url(char *s)
{
	static char hex[] = "0123456789ABCDEF";
	for (; *s; s++) {
		uint8 ch = (uint8)*s;
		char c[4] = {*s, 0, 0, 0};
		if (ch <= ' ' || ch >= 127 || strchr("\"#%&<>?", *s)) {
			c[0] = '%';
			c[1] = hex[ch >> 4];
			c[2] = hex[ch & 15];
		}
		put(c);
	}
}

static void put_header(char *status, char *type)
{
	put("HTTP/1.0 ");
	put(status);
	put("\r\nServer: Astra-httpd\r\nConnection: close\r\nContent-Type: ");
	put(type);
	put("\r\n");
}

/* 发完之后先只关闭发送方向, 等对方也关闭: 如果还有没读的请求内容就直接关闭, 对方会收到中断, 可能丢掉回答 */
static void finish(void)
{
	flush();
	sys_shutdown(conn);
	while (sys_recvfrom(conn, buf, sizeof(buf), NULL, 20) > 0)
		;
	sys_exit(0);
}

static void error(char *status)
{
	put_header(status, "text/plain");
	put("\r\n");
	put(status);
	put("\n");
	finish();
}

static char *type_of(char *name)
{
	static char *types[][2] = {{".html", "text/html; charset=utf-8"}, {".css", "text/css"}, {".js", "text/javascript"},
		{".png", "image/png"}, {".jpg", "image/jpeg"}, {".svg", "image/svg+xml"}};
	int n = strlen(name);
	for (uint32 i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		int k = strlen(types[i][0]);
		if (n > k && strcmp(name + n - k, types[i][0]) == 0)
			return types[i][1];
	}
	for (int i = n - 1; i >= 0 && name[i] != '/'; i--)
		if (name[i] == '.')
			return "text/plain; charset=utf-8"; // 源程序等: 在浏览器里直接显示
	return "application/octet-stream";
}

/* 列出目录; url以'/'结尾 */
static void list(int fd, char *url, uint32 size, int head)
{
	put_header("200 OK", "text/html; charset=utf-8");
	put("\r\n");
	if (head)
		finish();
	uint64 heap = sys_brk(0);
	if (sys_brk(heap + size) == (uint64)-1)
		finish();
	dentry_t *de = (dentry_t *)heap;
	uint32 n = sys_get_dentries(fd, de, size) / sizeof(dentry_t);
	put("<!DOCTYPE html><title>Astra: ");
	put_html(url);
	put("</title><h1>");
	put_html(url);
	put("</h1><pre>\n");
	for (uint32 i = 0; i < n; i++) {
		if (strcmp(de[i].name, ".") == 0)
			continue;
		put("<a href=\"");
		put_url(url);
		put_url(de[i].name);
		put("\">");
		put_html(de[i].name);
		put("</a>\n");
	}
	put("</pre>\n");
	finish();
}

/* 解码%XX, 去掉?后面的部分; 不合法或者想离开目录返回0 */
static int decode(char *s)
{
	char *d = s;
	for (; *s && *s != '?'; s++) {
		int c = *s;
		if (c == '%') {
			c = 0;
			for (int i = 0; i < 2; i++) {
				char h = *++s;
				int v = h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1;
				if (v < 0)
					return 0;
				c = c << 4 | v;
			}
			if (c == 0)
				return 0;
		}
		*d++ = (char)c;
	}
	*d = 0;
	return 1;
}

/* ".."只在末尾允许 (目录列表里的上级目录), 去掉最后一段代替它; 其他位置的拒绝 */
static int confine(char *s)
{
	int n = strlen(s);
	if (n >= 3 && strcmp(s + n - 3, "/..") == 0) {
		n -= 3;
		while (n > 0 && s[n - 1] != '/')
			n--;
		s[n > 0 ? n : 1] = 0;
	}
	for (char *p = s; *p; p++)
		if (p[0] == '/' && p[1] == '.' && p[2] == '.' && (p[3] == '/' || p[3] == 0))
			return 0;
	return s[0] == '/';
}

static void serve(netaddr_t *from)
{
	/* 读请求直到空行; 一个只连接不说话的客户最多占用10秒 */
	uint32 have = 0;
	int n, done = 0;
	uint64 end = sys_uptime() + 100;
	while (!done) {
		uint64 now = sys_uptime();
		n = now < end ? sys_recvfrom(conn, buf + have, sizeof(buf) - 1 - have, NULL, (uint32)(end - now)) : 0;
		if (n <= 0)
			sys_exit(1);
		have += n;
		buf[have] = 0;
		for (char *p = buf; (p = strchr(p, '\n')) != NULL && !done; p++)
			done = p[1] == '\n' || (p[1] == '\r' && p[2] == '\n');
		if (!done && have == sizeof(buf) - 1)
			error("400 Bad Request");
	}
	char *url = strchr(buf, ' '), *stop = url ? strchr(url + 1, ' ') : NULL, ip[16];
	if (url == NULL || stop == NULL)
		error("400 Bad Request");
	*url++ = 0;
	*stop = 0;
	fprintf(STDOUT, "%s %s %s\n", ip_str(from->ip, ip), buf, url);
	int head = strcmp(buf, "HEAD") == 0;
	if (!head && strcmp(buf, "GET") != 0)
		error("501 Not Implemented");
	if (!decode(url) || strlen(url) > 400)
		error("400 Bad Request");
	if (!confine(url))
		error("403 Forbidden");

	file_stat_t st;
	path[0] = '.';
	strcpy(path + 1, url);
	n = strlen(path);
	int fd = (int)sys_open(path, OPEN_READ);
	if (fd < 0 || sys_fstat(fd, &st) == (uint32)-1 || st.type == TYPE_DIVICE)
		error("404 Not Found");
	if (st.type == TYPE_DIR) {
		uint32 size = st.size;
		if (path[n - 1] != '/') {
			path[n] = '/';
			path[++n] = 0;
		}
		strcpy(path + n, "index.html");
		int index = (int)sys_open(path, OPEN_READ);
		if (index < 0 || sys_fstat(index, &st) == (uint32)-1 || st.type != TYPE_DATA) {
			path[n] = 0;
			list(fd, path + 1, size, head);
		}
		fd = index;
	}
	put_header("200 OK", type_of(path));
	put("Content-Length: ");
	put_uint(st.size);
	put("\r\n\r\n");
	flush();
	uint32 left = head ? 0 : st.size;
	while (left > 0 && (n = (int)sys_read(fd, sizeof(buf), buf)) > 0) {
		if (sys_write(conn, n, buf) != (uint32)n)
			sys_exit(1);
		left -= (uint32)n < left ? (uint32)n : left;
	}
	finish();
}

void main(int argc, char *argv[])
{
	int port = 80, i = 1;
	if (argc > 2 && strcmp(argv[1], "-p") == 0) {
		port = atoi(argv[2]);
		i = 3;
	}
	if (argc > i + 1 || port <= 0 || port > 65535) {
		fprintf(STDERR, "usage: httpd [-p port] [directory]\n");
		sys_exit(2);
	}
	if (argc == i + 1 && sys_chdir(argv[i]) == (uint32)-1) {
		fprintf(STDERR, "httpd: cannot enter %s\n", argv[i]);
		sys_exit(1);
	}
	int l = sys_socket(SOCK_TCP);
	if (l < 0 || sys_bind(l, port) < 0 || sys_listen(l, 8) < 0) {
		fprintf(STDERR, "httpd: cannot listen on port %d\n", port);
		sys_exit(1);
	}
	fprintf(STDOUT, "httpd: listening on port %d\n", port);
	while (1) {
		while (sys_waitpid(-1, NULL, WAIT_NOHANG) > 0)
			;
		netaddr_t from;
		conn = sys_accept(l, &from, 10); // 定期醒来回收子进程
		if (conn == NET_EAGAIN || conn == NET_EINTR)
			continue;
		if (conn < 0) {
			sys_sleep(1); // 资源暂时用完了
			continue;
		}
		int pid = (int)sys_fork();
		if (pid == 0) {
			sys_close(l);
			serve(&from);
		}
		if (pid < 0)
			sys_waitpid(-1, NULL, 0);
		sys_close(conn);
	}
}
