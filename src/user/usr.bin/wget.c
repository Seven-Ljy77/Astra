/*
 * 来源: 本项目原创，拓展十五（网络）。GPL v2。
 * 参考: 协议依据 RFC 1945 (HTTP/1.0)。
 */
/*
 * wget: 用HTTP下载文件
 *   wget [-O 文件] 网址        网址如 http://example.com/a.txt 或 10.0.2.2:8000/a.txt
 *   -O -  输出到标准输出; 默认存成网址的最后一段, 没有则是index.html
 * 使用HTTP/1.0: 服务器发完内容就关闭连接, 不需要处理分块编码。不支持https。
 */
#include "help.h"

static int out = -1;
static char *out_name;

static void die(char *what, char *arg)
{
	fprintf(STDERR, "wget: %s%s\n", what, arg);
	if (out > STDERR) {
		sys_close(out);
		sys_unlink(out_name); // 不留下只有一半的文件
	}
	sys_exit(1);
}

static char *net_error(int e)
{
	return e == NET_EREFUSED ? "connection refused" : e == NET_ETIMEDOUT || e == NET_EAGAIN ? "timed out" :
	       e == NET_EUNREACH ? "network is unreachable" : e == NET_ERESET ? "connection reset" :
	       e == NET_EINTR ? "interrupted" : "failed";
}

/* 在头部中找字段 (名字不分大小写), 返回它的值, 没有返回NULL; 值以\r结尾 */
static char *header(char *h, char *name)
{
	while ((h = strchr(h, '\n')) != NULL) {
		h++;
		int i = 0;
		while (name[i] && (h[i] | 0x20) == name[i])
			i++;
		if (name[i] == 0 && h[i] == ':') {
			h += i + 1;
			while (*h == ' ')
				h++;
			return h;
		}
	}
	return NULL;
}

static char buf[4096 + 1];

void main(int argc, char *argv[])
{
	char *url = NULL;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-O") == 0 && i + 1 < argc)
			out_name = argv[++i];
		else if (argv[i][0] != '-' && url == NULL)
			url = argv[i];
		else
			url = "";
	}
	if (url == NULL || *url == 0 || strlen(url) > 1000) {
		fprintf(STDERR, "usage: wget [-O file] url\n");
		sys_exit(2);
	}

	/* 拆开网址: 主机[:端口][/路径] */
	if (strncmp(url, "https://", 8) == 0)
		die("https is not supported", "");
	if (strncmp(url, "http://", 7) == 0)
		url += 7;
	char host[256], *path = strchr(url, '/');
	int n = path ? (int)(path - url) : strlen(url);
	if (path == NULL)
		path = "/";
	if (n == 0 || n >= (int)sizeof(host))
		die("bad url", "");
	memmove(host, url, n);
	host[n] = 0;
	netaddr_t to = {0, 80, 0};
	char *colon = strchr(host, ':');
	if (colon) {
		int port = atoi(colon + 1);
		if (port <= 0 || port > 65535)
			die("bad port in ", host);
		to.port = (uint16)port;
		*colon = 0;
	}
	if (host_resolve(host, &to.ip) < 0)
		die("unknown host ", host);
	if (colon)
		*colon = ':'; // Host字段里要带上端口

	int fd = sys_socket(SOCK_TCP);
	if (fd < 0)
		die("cannot create socket", "");
	int e = sys_connect(fd, &to, 100);
	if (e < 0)
		die("connect: ", net_error(e));
	fprintf(fd, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: Astra-wget\r\nConnection: close\r\n\r\n", path, host);

	/* 读头部, 直到空行 */
	uint32 have = 0;
	char *body = NULL;
	while (body == NULL) {
		if (have == sizeof(buf) - 1)
			die("the response header is too long", "");
		n = sys_recvfrom(fd, buf + have, sizeof(buf) - 1 - have, NULL, 300);
		if (n <= 0)
			die("no response: ", n == 0 ? "connection closed" : net_error(n));
		have += n;
		buf[have] = 0;
		for (char *p = buf; (p = strchr(p, '\n')) != NULL && body == NULL; p++)
			if (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))
				body = p + (p[1] == '\n' ? 2 : 3);
	}
	body[-1] = 0;
	char *line_end = strchr(buf, '\r');
	char *status = strchr(buf, ' ');
	if (strncmp(buf, "HTTP/", 5) != 0 || status == NULL)
		die("this is not an HTTP server", "");
	char *length = header(buf, "content-length");
	char *location = header(buf, "location");
	char *coding = header(buf, "transfer-encoding");
	uint32 want = length ? (uint32)atoi(length) : 0;
	if (line_end)
		*line_end = 0;
	if (status[1] == '3' && location) {
		char *end = strchr(location, '\r');
		if (end)
			*end = 0;
		die("moved to ", location);
	}
	if (status[1] != '2')
		die("the server answered", status);
	if (coding)
		die("chunked encoding is not supported", "");

	/* 内容 */
	if (out_name == NULL) {
		out_name = "index.html";
		for (char *p = path; *p && *p != '?'; p++)
			if (*p == '/' && p[1] && p[1] != '?')
				out_name = p + 1;
		char *q = strchr(out_name, '?');
		if (q)
			*q = 0;
	}
	if (strcmp(out_name, "-") == 0)
		out = STDOUT;
	else if ((out = (int)sys_open(out_name, OPEN_CREATE | OPEN_WRITE | OPEN_TRUNC)) < 0)
		die("cannot create ", out_name);
	uint64 start = sys_uptime();
	uint32 total = 0;
	n = (int)(have - (body - buf));
	while (1) {
		if (n > 0 && sys_write(out, n, body) != (uint32)n)
			die("write failed", "");
		total += n;
		if (length && total >= want)
			break;
		n = sys_recvfrom(fd, buf, sizeof(buf) - 1, NULL, 300);
		if (n < 0)
			die("receive: ", net_error(n));
		if (n == 0)
			break;
		body = buf;
	}
	if (length && total != want)
		die("the connection was closed too early", "");
	if (out != STDOUT) {
		sys_close(out);
		fprintf(STDOUT, "%s: %d bytes in %d ticks\n", out_name, total, (int)(sys_uptime() - start));
	}
	sys_exit(0);
}
