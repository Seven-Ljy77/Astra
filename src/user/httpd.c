/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 协议依据 RFC 1945 (HTTP/1.0)。
 */
/*
 * httpd: 一个小的网页服务器, 提供目录里的文件
 *   httpd [-p 端口] [目录]      默认端口80, 当前目录; 用 & 放到后台运行
 * 目录里有index.html时返回它, 否则列出目录的内容。
 * 每个连接fork一个子进程处理, 一个慢的客户不会挡住其他人。每个连接只回答一个请求 (HTTP/1.0)。
 * 另外有两个地址不对应文件, 供欢迎页 /home/Astra.html 使用:
 *   GET  /api/status        系统状态 (JSON): 运行时间、内存、磁盘、进程列表
 *   POST /api/run/示例名    编译并运行/home/demo里的一个示例, 边运行边返回输出; 只接受固定的几个
 * 用 make run FWD=8080 启动时, 宿主机的浏览器可以打开 http://localhost:8080/
 */
#include "help.h"

static char buf[4096], path[512];

/* 内存中的输出缓冲: 头部和目录列表攒够一页再发送 */
static char page[4096];
static uint32 page_len;
static int conn;

/* 同时最多运行RUN_MAX个示例: 管道里放着这么多个字节, 运行前取走一个, 结束后放回 */
#define RUN_MAX 2
static uint32 gate[2];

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

static void put_json(char *s)
{
	put("\"");
	for (; *s; s++) {
		char c[2] = {*s, 0};
		put(*s == '"' ? "\\\"" : *s == '\\' ? "\\\\" : *s < ' ' ? "?" : c);
	}
	put("\"");
}

static void field(char *name, uint32 n)
{
	put(",\"");
	put(name);
	put("\":");
	put_uint(n);
}

/* 系统状态; 内存与磁盘的单位是KB, 时间的单位是滴答 (0.1秒) */
static void status(int head)
{
	static char *states[] = {"", "r", "R", "S", "Z", "T"}; // 与ps相同
	utsname_t u;
	memstat_t m;
	statfs_t d;
	procinfo_t p;
	put_header("200 OK", "application/json");
	put("Cache-Control: no-store\r\n\r\n");
	if (head)
		finish();
	if (sys_uname(&u) != 0 || sys_memstat(&m) != 0 || sys_statfs(&d) != 0)
		finish();
	put("{\"release\":");
	put_json(u.release);
	field("ncpu", u.ncpu);
	field("uptime", (uint32)sys_uptime());
	field("mem_total", (m.total_kernel_pages + m.total_user_pages) * 4);
	field("mem_free", (m.free_kernel_pages + m.free_user_pages) * 4);
	field("cow_faults", (uint32)m.cow_faults);
	field("lazy_faults", (uint32)m.lazy_faults);
	field("disk_total", d.total_blocks * (d.block_size / 1024));
	field("disk_free", d.free_blocks * (d.block_size / 1024));
	put(",\"procs\":[");
	int self = (int)sys_getpid(), first = 1;
	for (uint32 slot = 0; sys_procinfo(slot, &p) == 0; slot++) {
		if (p.pid == 0 || p.pid == self) // 不列出正在回答这个请求的进程
			continue;
		put(first ? "{\"name\":" : ",{\"name\":");
		first = 0;
		put_json(p.name[0] ? p.name : "(init)");
		put(",\"state\":");
		put_json(p.state >= 0 && p.state <= 5 ? states[p.state] : "?");
		field("pid", (uint32)p.pid);
		field("ppid", (uint32)p.ppid);
		field("prio", (uint32)p.prio);
		field("cpu", (uint32)p.cpu_ticks);
		field("vsz", (uint32)(p.vsz_pages * 4));
		put("}");
	}
	put("]}\n");
	finish();
}

#define RUN_TICKS 100        // 编译和运行各自最多10秒
#define RUN_OUTPUT 65536     // 最多返回的输出

static uint32 now_ms(void) { return (uint32)(rdtime() / 10000); }

/*
 * 运行一个程序, 把它的输出边读边发给浏览器; 返回退出码, 超时或输出太多返回-1
 * 程序在自己的进程组里, 这样能连同它创建的子进程一起终止;
 * 读管道不能设置超时, 所以另有一个进程负责计时 (也在自己的组里: httpd被终止时它仍然会结束这个程序)
 */
static int run(char **args)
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
		sys_close(conn);
		if (sys_pipe(in) == 0) { // 标准输入立即结束, 不与shell争抢键盘
			sys_dup2(in[0], STDIN);
			sys_close(in[0]);
			sys_close(in[1]);
		}
		sys_exec(args[0], args);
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
		sys_close(conn);
		sys_sleep(RUN_TICKS);
		sys_kill(-pid, SIGKILL);
		sys_exit(0);
	}
	uint64 start = sys_uptime();
	int n, ok = timer > 0; // 没有计时的进程就不运行
	while (ok && (n = (int)sys_read(fds[0], sizeof(buf), buf)) > 0) {
		sent += n;
		ok = sent <= RUN_OUTPUT && sys_write(conn, n, buf) == (uint32)n; // 写失败: 浏览器已经离开
	}
	if (!ok)
		sys_kill(-pid, SIGKILL);
	sys_close(fds[0]);
	sys_waitpid(pid, &code, 0);
	if (timer > 0) {
		sys_kill(timer, SIGKILL);
		sys_waitpid(timer, NULL, 0);
	}
	return !ok || (code == 128 + SIGKILL && sys_uptime() - start >= RUN_TICKS) ? -1 : (int)code;
}

static void run_demo(char *name)
{
	static char *demos[] = {"hello.c", "mandel.c", "orbit.c", "sort.c", "life.c", "signal.c", "mandel.py"};
	uint32 i = 0, n = sizeof(demos) / sizeof(demos[0]);
	while (i < n && strcmp(name, demos[i]) != 0)
		i++;
	if (i == n)
		error("404 Not Found");
	static char src[80] = "/home/demo/", out[24] = "/.httpd-";
	strcpy(src + strlen(src), demos[i]);
	int pid = (int)sys_getpid(), len = strlen(out), code = 0;
	for (int k = 1000000; k > 0; k /= 10) // 每次运行用不同的文件名
		out[len++] = (char)('0' + pid / k % 10);

	char token;
	if (sys_read(gate[0], 1, &token) != 1)
		error("503 Service Unavailable");
	put_header("200 OK", "text/plain; charset=utf-8");
	put("Cache-Control: no-store\r\n\r\n");
	flush();
	uint32 t0 = now_ms(), t1 = t0;
	int python = strcmp(src + strlen(src) - 3, ".py") == 0;
	if (python) {
		char *args[] = {"/bin/python", src, NULL};
		code = run(args);
	} else {
		char *cc[] = {"/bin/gcc", src, "-o", out, strcmp(name, "orbit.c") == 0 ? "-lm" : NULL, NULL}, *args[] = {out, NULL};
		code = run(cc);
		t1 = now_ms();
		if (code == 0)
			code = run(args);
		sys_unlink(out);
	}
	uint32 t2 = now_ms();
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
	finish();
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
	if (strcmp(url, "/api/status") != 0) // 欢迎页每秒请求一次, 不打印
		fprintf(STDOUT, "%s %s %s\n", ip_str(from->ip, ip), buf, url);
	int head = strcmp(buf, "HEAD") == 0;
	if (strcmp(buf, "POST") == 0 && strncmp(url, "/api/run/", 9) == 0)
		run_demo(url + 9);
	if (!head && strcmp(buf, "GET") != 0)
		error("501 Not Implemented");
	if (!decode(url) || strlen(url) > 400)
		error("400 Bad Request");
	if (!confine(url))
		error("403 Forbidden");
	if (strcmp(url, "/api/status") == 0)
		status(head);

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
	if (sys_pipe(gate) != 0 || sys_write(gate[1], RUN_MAX, "..") != RUN_MAX) {
		fprintf(STDERR, "httpd: cannot create a pipe\n");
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
