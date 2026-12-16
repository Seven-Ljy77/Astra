/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 协议依据 RFC 1945 (HTTP/1.0)。
 */
/*
 * httpd: 一个小的网页服务器, 提供目录里的文件
 *   httpd [-p 端口] [目录]      默认端口80, 当前目录; 用 & 放到后台运行
 * 目录里有index.html时返回它, 否则列出目录的内容。
 * 每个连接fork一个子进程处理, 一个慢的客户不会挡住其他人。协议与运行程序的部分在http.c, 与code共用。
 * 另外有两个地址不对应文件, 供欢迎页 /home/Astra.html 使用:
 *   GET  /api/status        系统状态 (JSON): 运行时间、内存、磁盘、进程列表
 *   POST /api/run/示例名    编译并运行/home/demo里的一个示例, 边运行边返回输出; 只接受固定的几个
 * 用 make run FWD=8080 启动时, 宿主机的浏览器可以打开 http://localhost:8080/
 */
#include "http.h"

static char path[560];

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
		http_finish();
	uint64 heap = sys_brk(0);
	if (sys_brk(heap + size) == (uint64)-1)
		http_finish();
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
	http_finish();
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
		http_finish();
	if (sys_uname(&u) != 0 || sys_memstat(&m) != 0 || sys_statfs(&d) != 0)
		http_finish();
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
	http_finish();
}

#define RUN_TICKS 100        // 编译和运行各自最多10秒
#define RUN_OUTPUT 65536     // 最多返回的输出

static void run_demo(char *name)
{
	static char *demos[] = {"hello.c", "mandel.c", "orbit.c", "sort.c", "life.c", "signal.c", "mandel.py"};
	for (uint32 i = 0; i < sizeof(demos) / sizeof(demos[0]); i++) {
		if (strcmp(name, demos[i]) != 0)
			continue;
		static char src[80] = "/home/demo/";
		char *args[] = {demos[i], NULL};
		strcpy(src + strlen(src), demos[i]);
		http_run_source(src, args, strcmp(name, "orbit.c") == 0 ? "-lm" : NULL, NULL, RUN_TICKS, RUN_OUTPUT);
	}
	http_error("404 Not Found");
}

static void serve(netaddr_t *from)
{
	char *url = http_url, ip[16];
	int n, head = strcmp(http_method, "HEAD") == 0;
	if (strcmp(url, "/api/status") != 0) // 欢迎页每秒请求一次, 不打印
		fprintf(STDOUT, "%s %s %s\n", ip_str(from->ip, ip), http_method, url);
	if (strcmp(http_method, "POST") == 0 && strncmp(url, "/api/run/", 9) == 0)
		run_demo(url + 9);
	if (!head && strcmp(http_method, "GET") != 0)
		http_error("501 Not Implemented");
	if (!confine(url))
		http_error("403 Forbidden");
	if (strcmp(url, "/api/status") == 0)
		status(head);

	file_stat_t st;
	path[0] = '.';
	strcpy(path + 1, url);
	n = strlen(path);
	int fd = (int)sys_open(path, OPEN_READ);
	if (fd < 0 || sys_fstat(fd, &st) == (uint32)-1 || st.type == TYPE_DIVICE)
		http_error("404 Not Found");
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
	if (!head)
		http_send_file(fd, st.size);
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
	http_server("httpd", port, serve);
}
