/*
 * 来源: 本项目原创，拓展十七（浏览器编辑器）。GPL v2。
 */
/*
 * code: 在浏览器里编辑、运行Astra里的程序
 *   code [-p 端口]      默认端口81; 用 & 放到后台运行
 * 用 make run FWD=8080 启动时, 宿主机的浏览器打开 http://localhost:8081/
 *
 * 编辑页面是 /lib/code/index.html, 它通过下面的请求操作文件; "路径"是从根目录开始的完整路径:
 *   GET    /fs路径       目录: 用JSON返回内容; 文件: 返回内容, ETag头是内容的校验和
 *   PUT    /fs路径       保存文件; If-Match: 只有现在的内容还是这个校验和时才保存; If-None-Match: * 只新建
 *   DELETE /fs路径       删除文件或空目录
 *   POST   /mkdir路径    新建目录
 *   POST   /rename路径   改名, 正文是新的路径; 不会覆盖已有的文件
 *   POST   /run路径      编译并运行, 正文第一行是参数, 其余是标准输入; 断开连接就终止程序
 *   GET    /term         升级为WebSocket, 打开一个终端 (见wsterm.c)
 *
 * 安全: 文件请求只能修改/home里的内容 (终端里的sh没有这个限制, 打开终端等于完整的控制权)。浏览器里的其他网站也能向localhost发请求, 用两个办法拒绝它们:
 *   - 修改和运行的请求必须带 X-Astra 头: 别的网站加上自定义的头时, 浏览器会先来询问, 这里不同意
 *   - Host头必须是localhost或者IP地址: 防止别的网站把自己的域名解析成127.0.0.1来冒充同一个网站
 */
#include "http.h"
#include "wsterm.h"

#define FILE_MAX (4 * 1024 * 1024)  // 能保存的最大文件
#define RUN_TICKS 600               // 编译和运行各自最多60秒 (网页上可以随时停止)
#define RUN_OUTPUT (256 * 1024)
#define PAGE "/lib/code/index.html"

static char new_path[MAXLEN_STR + 1];
static int server_pid;

static void done(char *status)
{
	put_header(status, "text/plain");
	put("\r\n");
	http_finish();
}

/* 完整的路径, 不含空的部分和 . .. ; 超过内核限制的长度会被截断成另一个文件, 所以也不接受 */
static int valid(char *p)
{
	if (p[0] != '/' || strlen(p) > MAXLEN_STR)
		return 0;
	if (p[1] == 0)
		return 1; // 根目录
	while (*p) {
		char *name = ++p;
		while (*p && *p != '/') {
			if ((uint8)*p < ' ' || *p == 127)
				return 0;
			p++;
		}
		int n = p - name;
		if (n == 0 || n >= MAXLEN_FILENAME || (name[0] == '.' && (n == 1 || (n == 2 && name[1] == '.'))))
			return 0;
	}
	return 1;
}

static void check_writable(char *p)
{
	if (!valid(p))
		http_error("400 Bad Path");
	if (strncmp(p, "/home/", 6) != 0)
		http_error("403 Only Files In /home Can Be Changed");
}

/* 打开并得到类型; 不存在返回-1 */
static int open_stat(char *p, file_stat_t *st)
{
	int fd = (int)sys_open(p, OPEN_READ);
	if (fd >= 0 && sys_fstat(fd, st) == (uint32)-1) {
		sys_close(fd);
		return -1;
	}
	return fd;
}

/* 内容的校验和 (FNV-1a, 64位) 写成16进制, 带引号 */
#define TAG_LEN 19
static uint64 hash(uint64 h, char *p, uint32 n)
{
	while (n-- > 0)
		h = (h ^ (uint8)*p++) * 0x100000001b3ul;
	return h;
}

static void tag_text(char *s, uint64 h)
{
	*s++ = '"';
	for (int i = 60; i >= 0; i -= 4)
		*s++ = "0123456789abcdef"[h >> i & 15];
	*s++ = '"';
	*s = 0;
}

static void file_tag(int fd, char *tag)
{
	uint64 h = 0xcbf29ce484222325ul;
	int n;
	sys_lseek(fd, 0, LSEEK_SET);
	while ((n = (int)sys_read(fd, sizeof(http_buf), http_buf)) > 0)
		h = hash(h, http_buf, n);
	sys_lseek(fd, 0, LSEEK_SET);
	tag_text(tag, h);
}

static void list(char *dir, int fd, uint32 size)
{
	uint64 heap = sys_brk(0);
	if (sys_brk(heap + size) == (uint64)-1 || sys_chdir(dir) == (uint32)-1)
		http_error("500 Internal Server Error");
	dentry_t *de = (dentry_t *)heap;
	uint32 n = sys_get_dentries(fd, de, size) / sizeof(dentry_t);
	put_header("200 OK", "application/json");
	put("Cache-Control: no-store\r\n\r\n[");
	int first = 1;
	for (uint32 i = 0; i < n; i++) {
		file_stat_t st;
		if (strcmp(de[i].name, ".") == 0 || strcmp(de[i].name, "..") == 0)
			continue;
		int f = open_stat(de[i].name, &st);
		if (f < 0)
			continue;
		sys_close(f);
		if (st.type == TYPE_DIVICE)
			continue;
		put(first ? "\n{\"name\":" : ",\n{\"name\":");
		first = 0;
		put_json(de[i].name);
		put(st.type == TYPE_DIR ? ",\"dir\":true,\"size\":" : ",\"dir\":false,\"size\":");
		put_uint(st.size);
		put("}");
	}
	put("]\n");
	http_finish();
}

static void get(char *p, int head)
{
	file_stat_t st;
	char tag[TAG_LEN];
	if (!valid(p))
		http_error("400 Bad Path");
	int fd = open_stat(p, &st);
	if (fd < 0 || st.type == TYPE_DIVICE)
		http_error("404 Not Found");
	if (st.type == TYPE_DIR)
		list(p, fd, st.size);
	file_tag(fd, tag);
	/* 一律当作纯文本: 磁盘上的网页不能以编辑器的身份运行脚本 */
	put_header("200 OK", "text/plain; charset=utf-8");
	put("X-Content-Type-Options: nosniff\r\nCache-Control: no-store\r\nETag: ");
	put(tag);
	put("\r\nContent-Length: ");
	put_uint(st.size);
	put("\r\n\r\n");
	if (!head)
		http_send_file(fd, st.size);
	http_finish();
}

/* 保存: 先写进临时文件, 完整收到之后用rename替换, 中途断开、磁盘满或断电时原来的文件都不变 */
static void save(char *p)
{
	char temp[32], tag[TAG_LEN], old[TAG_LEN], *want;
	file_stat_t st;
	int len = http_body_length(), n, fd;
	uint32 got = 0;
	uint64 h = 0xcbf29ce484222325ul;
	if (len < 0)
		http_error("411 Length Required");
	if (len > FILE_MAX)
		http_error("413 File Too Large");
	http_temp_name(temp, ".save");
	fd = (int)sys_open(temp, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	if (fd < 0)
		http_error("507 Cannot Create File");
	while ((n = http_body_read(http_buf, sizeof(http_buf))) > 0) {
		if (sys_write(fd, n, http_buf) != (uint32)n) {
			sys_unlink(temp);
			http_error("507 Disk Full");
		}
		h = hash(h, http_buf, n);
		got += n;
	}
	sys_close(fd);
	if (got != (uint32)len) { // 没有收完
		sys_unlink(temp);
		sys_exit(1);
	}
	/* 收完之后再检查, 这样检查与替换之间的时间很短 */
	char *error = NULL;
	int exists = (fd = open_stat(p, &st)) >= 0;
	if (exists && st.type != TYPE_DATA)
		error = "409 Not A File";
	else if (exists && http_header("If-None-Match") != NULL)
		error = "412 File Already Exists";
	else if (exists) {
		file_tag(fd, old); // 先算, http_header的结果不会被它覆盖
		want = http_header("If-Match");
		if (want != NULL && strcmp(want, old) != 0)
			error = "412 File Has Changed";
	} else if (http_header("If-Match") != NULL)
		error = "412 File Was Deleted";
	if (fd >= 0)
		sys_close(fd);
	if (error == NULL && sys_rename(temp, p) != 0)
		error = "409 Cannot Save Here";
	if (error != NULL) {
		sys_unlink(temp);
		http_error(error);
	}
	sys_sync(); // 回答"已保存"时内容已经在磁盘上
	tag_text(tag, h);
	put_header(exists ? "200 OK" : "201 Created", "text/plain");
	put("ETag: ");
	put(tag);
	put("\r\n\r\n");
	http_finish();
}

static void rename_to(char *p)
{
	file_stat_t st;
	uint32 have = 0;
	int n, fd;
	while (have < sizeof(new_path) - 1 && (n = http_body_read(new_path + have, sizeof(new_path) - 1 - have)) > 0)
		have += n;
	new_path[have] = 0;
	if ((int)have != http_body_length())
		http_error("400 Bad Path");
	check_writable(new_path);
	if ((fd = open_stat(p, &st)) < 0)
		http_error("404 Not Found");
	sys_close(fd);
	if (st.type == TYPE_DIR)
		http_error("409 Directories Cannot Be Renamed");
	if ((fd = open_stat(new_path, &st)) >= 0)
		http_error("409 Already Exists");
	if (sys_rename(p, new_path) != 0)
		http_error("409 Cannot Rename");
	done("204 No Content");
}

/* 正文: 第一行是参数 (用空格分开), 其余的内容存进临时文件作为标准输入 */
static void run(char *p)
{
	static char line[1024];
	static char *args[ELF_MAXARGS + 1];
	char input[32], *name = p;
	uint32 have = 0;
	int n, argc = 1;
	if (http_source_type(p) == 0)
		http_error("400 Only .c And .py Files Can Be Run");
	char c = 0;
	while (http_body_read(&c, 1) > 0 && c != '\n') {
		if (have == sizeof(line) - 1)
			http_error("400 Too Many Arguments");
		line[have++] = c;
	}
	for (char *s = p; *s; s++)
		if (*s == '/')
			name = s + 1;
	args[0] = name;
	for (char *s = line; *s;) {
		if (*s == ' ') {
			*s++ = 0;
			continue;
		}
		if (argc == ELF_MAXARGS - 2) // python还要占用一个
			http_error("400 Too Many Arguments");
		args[argc++] = s;
		while (*s && *s != ' ')
			s++;
		if (s - args[argc - 1] >= (int)ELF_MAXARG_LEN)
			http_error("400 Argument Too Long");
	}
	http_temp_name(input, ".in");
	int fd = (int)sys_open(input, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC);
	if (fd < 0)
		http_error("507 Cannot Create File");
	while ((n = http_body_read(http_buf, sizeof(http_buf))) > 0)
		if (sys_write(fd, n, http_buf) != (uint32)n)
			break;
	sys_close(fd);
	/* 在源文件所在的目录里运行, 程序可以用相对路径打开旁边的文件 */
	static char dir[MAXLEN_STR + 1];
	memmove(dir, p, name - p);
	sys_chdir(dir);
	http_run_source(p, args, "-lm", input, RUN_TICKS, RUN_OUTPUT);
}

static int host_allowed(void)
{
	char *h = http_header("Host"), *colon;
	uint32 ip;
	if (h == NULL) // 浏览器总会带上; 没有的是命令行工具
		return 1;
	if ((colon = strchr(h, ':')) != NULL)
		*colon = 0;
	return strcmp(h, "localhost") == 0 || ip_parse(h, &ip);
}

static void show_page(char *path, char *type, int head)
{
	file_stat_t st;
	int fd = open_stat(path, &st);
	if (fd < 0)
		http_error("500 Missing Page");
	put_header("200 OK", type);
	/* 不允许别的网站把编辑器嵌进自己的网页, 诱导用户点击 */
	put("X-Frame-Options: DENY\r\nCache-Control: no-store\r\nContent-Length: ");
	put_uint(st.size);
	put("\r\n\r\n");
	if (!head)
		http_send_file(fd, st.size);
	http_finish();
}

/* url以prefix开头时返回后面的路径 */
static char *under(char *prefix)
{
	int n = strlen(prefix);
	return strncmp(http_url, prefix, n) == 0 && http_url[n] == '/' ? http_url + n : NULL;
}

static void serve(netaddr_t *from)
{
	char *m = http_method, *p;
	int head = strcmp(m, "HEAD") == 0;
	if (!host_allowed())
		http_error("403 Forbidden Host");
	if (head || strcmp(m, "GET") == 0) {
		if (strcmp(http_url, "/") == 0)
			show_page(PAGE, "text/html; charset=utf-8", head);
		if (strcmp(http_url, "/term.js") == 0)
			show_page("/lib/code/term.js", "text/javascript; charset=utf-8", head);
		if (!head && strcmp(http_url, "/term") == 0)
			term_serve(server_pid, from);
		if ((p = under("/fs")) != NULL)
			get(p, head);
		http_error("404 Not Found");
	}
	int put_file = strcmp(m, "PUT") == 0, del = strcmp(m, "DELETE") == 0;
	if (!put_file && !del && strcmp(m, "POST") != 0)
		http_error("501 Not Implemented");
	if (http_header("X-Astra") == NULL)
		http_error("403 Missing X-Astra Header");
	char ip[16];
	fprintf(STDOUT, "code: %s %s %s\n", ip_str(from->ip, ip), m, http_url);
	if (put_file || del) {
		if ((p = under("/fs")) == NULL)
			http_error("404 Not Found");
		check_writable(p);
		if (put_file)
			save(p);
		if (sys_unlink(p) != 0)
			http_error("409 Cannot Delete (Not Empty Or Missing)");
		done("204 No Content");
	}
	if ((p = under("/mkdir")) != NULL) {
		check_writable(p);
		if (sys_mkdir(p) != 0)
			http_error("409 Cannot Create Directory");
		done("204 No Content");
	}
	if ((p = under("/rename")) != NULL) {
		check_writable(p);
		rename_to(p);
	}
	if ((p = under("/run")) != NULL) {
		check_writable(p);
		run(p);
	}
	http_error("404 Not Found");
}

void main(int argc, char *argv[])
{
	int port = 81;
	if (argc == 3 && strcmp(argv[1], "-p") == 0)
		port = atoi(argv[2]);
	if ((argc != 1 && argc != 3) || port <= 0 || port > 65535) {
		fprintf(STDERR, "usage: code [-p port]\n");
		sys_exit(2);
	}
	server_pid = (int)sys_getpid();
	http_server("code", port, serve);
}
