/*
 * 来源: 本项目原创，拓展十八（网页终端）。GPL v2。
 * 参考: 协议依据 RFC 6455 (WebSocket)；SHA-1 依据 RFC 3174。代码自行编写。
 */
/*
 * 网页终端的服务端
 *
 * 为什么用WebSocket: 按键要送到持有伪终端主端的那个进程。服务器为每个连接fork一个进程, 进程之间不能传递
 * 打开的文件, 所以"输出用长连接, 输入另发POST"时处理POST的进程拿不到主端。一个WebSocket连接双向传送,
 * 由一个会话进程持有主端, 按键的顺序也有保证。
 *
 * 消息: 浏览器发来的二进制消息是键盘输入, 文本消息是窗口大小"行 列"; 发给浏览器的二进制消息是终端输出。
 *
 * 进程: 会话进程 (浏览器→终端), 它fork出 sh 和一个转发进程 (终端→浏览器)。
 * 结束: 浏览器关闭连接、sh退出、或者服务器进程不在了 → 挂断终端 (SIGHUP), 2秒后强制结束还在的进程。
 *
 * 安全: WebSocket不受浏览器的同源限制, 别的网站也能连到localhost, 而且不能要求它带X-Astra这样的头,
 * 所以要求请求带Origin, 并且就是本页面的地址 (http://加Host头; Host头由code.c检查过是localhost或IP)。
 */
#include "wsterm.h"

#define OP_TEXT  1
#define OP_BIN   2
#define OP_CLOSE 8

/* ---- 握手 ---- */

static uint32 rol(uint32 v, int n) { return v << n | v >> (32 - n); }

/* SHA-1, 只用于握手; len < 120 */
static void sha1(const char *s, uint32 len, uint8 out[20])
{
	uint32 h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0}, w[80];
	uint8 block[128];
	uint32 n = len + 9 <= 64 ? 64 : 128;
	for (uint32 i = 0; i < n; i++)
		block[i] = i < len ? (uint8)s[i] : i == len ? 0x80 : 0;
	for (int i = 0; i < 4; i++)
		block[n - 1 - i] = (uint8)((len * 8) >> (8 * i));
	for (uint32 off = 0; off < n; off += 64) {
		for (int i = 0; i < 16; i++)
			w[i] = (uint32)block[off + 4 * i] << 24 | block[off + 4 * i + 1] << 16 |
			       block[off + 4 * i + 2] << 8 | block[off + 4 * i + 3];
		for (int i = 16; i < 80; i++)
			w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
		uint32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int i = 0; i < 80; i++) {
			uint32 f = i < 20 ? (b & c) | (~b & d) : i < 40 || i >= 60 ? b ^ c ^ d : (b & c) | (b & d) | (c & d);
			uint32 k = i < 20 ? 0x5a827999 : i < 40 ? 0x6ed9eba1 : i < 60 ? 0x8f1bbcdc : 0xca62c1d6;
			uint32 t = rol(a, 5) + f + e + k + w[i];
			e = d, d = c, c = rol(b, 30), b = a, a = t;
		}
		h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
	}
	for (int i = 0; i < 20; i++)
		out[i] = (uint8)(h[i / 4] >> (24 - 8 * (i % 4)));
}

static void base64(const uint8 *s, uint32 n, char *out)
{
	static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	for (uint32 i = 0; i < n; i += 3) {
		uint32 v = s[i] << 16 | (i + 1 < n ? s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
		*out++ = tab[v >> 18];
		*out++ = tab[v >> 12 & 63];
		*out++ = i + 1 < n ? tab[v >> 6 & 63] : '=';
		*out++ = i + 2 < n ? tab[v & 63] : '=';
	}
	*out = 0;
}

/* 检查请求并回答101; 不合要求时回答错误, 不返回 */
static void handshake(void)
{
	static char host[256];
	char *v = http_header("Host"), *origin, *key;
	if (v == NULL)
		http_error("403 Missing Host");
	strcpy(host, v);
	origin = http_header("Origin");
	if (origin == NULL || strncmp(origin, "http://", 7) != 0 || strcmp(origin + 7, host) != 0)
		http_error("403 Forbidden Origin");
	v = http_header("Upgrade");
	if (v == NULL || (strcmp(v, "websocket") != 0 && strcmp(v, "WebSocket") != 0))
		http_error("400 WebSocket Only");
	key = http_header("Sec-WebSocket-Key");
	if (key == NULL || strlen(key) != 24)
		http_error("400 Bad WebSocket Key");
	static char text[64];
	strcpy(text, key);
	strcpy(text + 24, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
	uint8 digest[20];
	char accept[32];
	sha1(text, strlen(text), digest);
	base64(digest, 20, accept);
	put("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ");
	put(accept);
	put("\r\n\r\n");
	http_flush();
}

/* 发送一个消息 (n < 65536); 浏览器已经离开时返回0 */
static int send_frame(int op, const void *data, uint32 n)
{
	static uint8 frame[4 + 1024];
	uint32 head = 2;
	frame[0] = (uint8)(0x80 | op);
	if (n < 126) {
		frame[1] = (uint8)n;
	} else {
		frame[1] = 126;
		frame[2] = (uint8)(n >> 8);
		frame[3] = (uint8)n;
		head = 4;
	}
	memmove(frame + head, data, n);
	return sys_write(http_conn, head + n, frame) == head + n;
}

/* ---- 会话进程 ---- */

static int listener_pid, forwarder, master;

/* 服务器进程和转发进程都还在 */
static int alive(void)
{
	if (forwarder > 0 && sys_waitpid(forwarder, NULL, WAIT_NOHANG) == forwarder)
		forwarder = 0;
	return forwarder > 0 && sys_kill(listener_pid, 0) == 0;
}

/* 从连接读正好n个字节; 连接结束或者会话应当结束返回0。每秒检查一次alive */
static int receive(uint8 *dst, uint32 n)
{
	static uint8 buf[1024];
	static uint32 have, off;
	while (n > 0) {
		if (off == have) {
			if (!alive())
				return 0;
			int r = sys_recvfrom(http_conn, buf, sizeof(buf), NULL, 10);
			if (r == NET_EAGAIN || r == NET_EINTR)
				continue;
			if (r <= 0)
				return 0;
			have = r, off = 0;
		}
		uint32 m = n < have - off ? n : have - off;
		memmove(dst, buf + off, m);
		dst += m, off += m, n -= m;
	}
	return 1;
}

/* 键盘输入写进终端; 终端里的程序几秒钟都不读时丢掉剩下的 */
static void type(uint8 *s, uint32 n)
{
	for (int idle = 0; n > 0 && idle < 30;) {
		int w = (int)sys_write(master, n, s);
		if (w < 0) // 终端已经结束
			return;
		idle = w == 0 ? idle + 1 : 0;
		if (w == 0 && !alive())
			return;
		s += w, n -= w;
	}
}

static void set_size(char *s)
{
	uint32 rows = atoi(s);
	char *col = strchr(s, ' ');
	uint32 cols = col != NULL ? atoi(col + 1) : 0;
	if (rows > 0 && rows <= 1000 && cols > 0 && cols <= 1000)
		sys_ttyctl(master, TTY_SWINSZ, rows << 16 | cols);
}

/* 浏览器 → 终端, 直到连接关闭或会话应当结束 */
static void receive_loop(void)
{
	static uint8 data[1024], mask[4], head[2];
	int message = 0;
	for (;;) {
		if (!receive(head, 2))
			return;
		int op = head[0] & 15;
		uint32 len = head[1] & 127;
		if (!(head[1] & 128) || len == 127) // 浏览器发的帧一定带掩码; 不接受超大的帧
			return;
		if (len == 126) {
			if (!receive(head, 2))
				return;
			len = head[0] << 8 | head[1];
		}
		if (!receive(mask, 4) || op == OP_CLOSE)
			return;
		if (op != 0 && op < 8)
			message = op;
		for (uint32 done = 0; done < len;) {
			uint32 n = len - done < sizeof(data) - 1 ? len - done : sizeof(data) - 1;
			if (!receive(data, n))
				return;
			for (uint32 i = 0; i < n; i++)
				data[i] ^= mask[(done + i) % 4];
			done += n;
			if (op >= 8) // ping、pong: 忽略内容
				continue;
			if (message == OP_BIN) {
				type(data, n);
			} else if (message == OP_TEXT) {
				data[n] = 0;
				set_size((char *)data);
			}
		}
	}
}

/* 终端 → 浏览器 */
static void forward(void)
{
	static char out[1024];
	int n;
	while ((n = (int)sys_read(master, sizeof(out), out)) > 0)
		if (!send_frame(OP_BIN, out, n))
			sys_exit(0);
	send_frame(OP_CLOSE, "\x03\xe8", 2); // 正常结束 (状态码1000)
	sys_exit(0);
}

static int own_group(void)
{
	procinfo_t info;
	int self = (int)sys_getpid();
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if (info.pid == self)
			return info.pgid;
	return self;
}

/* 打开着的网页终端数 (包括自己): 服务器的子进程里自成一组的就是会话进程 */
static int sessions(void)
{
	procinfo_t info;
	int n = 0;
	for (uint32 slot = 0; sys_procinfo(slot, &info) == 0; slot++)
		if (info.pid != 0 && info.ppid == listener_pid && info.pgid == info.pid && info.state != 4 /* ZOMBIE */)
			n++;
	return n;
}

static void refuse(char *why)
{
	send_frame(OP_BIN, why, strlen(why));
	send_frame(OP_CLOSE, "\x03\xf5", 2); // 1013: 稍后再试
	http_finish();
}

/* 启动sh, 成功返回它的进程号 */
static int start_shell(uint32 slave)
{
	int pid = (int)sys_fork();
	if (pid != 0)
		return pid;
	sys_close(master);
	http_close_all();
	sys_setpgid(0, 0);
	if (sys_ttyctl(slave, TTY_SETCTTY, 0) != 0)
		sys_exit(127);
	sys_tcsetpgrp((int)sys_getpid());
	for (int fd = STDIN; fd <= STDERR; fd++)
		sys_dup2(slave, fd);
	sys_close(slave);
	sys_chdir("/home");
	char *argv[] = {"sh", NULL};
	sys_exec("/bin/sh", argv);
	sys_exit(127);
	return 0;
}

void term_serve(int listener, netaddr_t *from)
{
	char ip[16];
	uint32 fds[2];
	listener_pid = listener;
	handshake();
	/* 自成一组: kill掉整个服务器进程组时它还在, 能把终端里的进程清理干净 */
	int group = own_group();
	sys_setpgid(0, 0);
	if (sessions() > TERM_MAX)
		refuse("code: too many terminals open\r\n");
	if (sys_openpty(fds) != 0)
		refuse("code: no free pseudo terminal\r\n");
	fprintf(STDOUT, "code: %s terminal\n", ip_str(from->ip, ip));
	master = (int)fds[0];
	int shell = start_shell(fds[1]);
	sys_close(fds[1]);
	if (shell > 0 && (forwarder = (int)sys_fork()) == 0)
		forward();
	if (shell > 0 && forwarder > 0)
		receive_loop();

	/* 清理: 先停掉转发进程, 再挂断; 忽略SIGHUP的进程2秒后强制结束 */
	if (forwarder > 0) {
		sys_kill(forwarder, SIGKILL);
		sys_waitpid(forwarder, NULL, 0);
	}
	sys_ttyctl(master, TTY_SIGNAL, SIGHUP);
	sys_shutdown(http_conn);
	for (int i = 0; i < 20 && sys_ttyctl(master, TTY_SIGNAL, 0) > 0; i++)
		sys_sleep(1);
	sys_ttyctl(master, TTY_SIGNAL, SIGKILL);
	while (sys_waitpid(-1, NULL, 0) > 0)
		;
	sys_close(master);
	sys_setpgid(0, group); // 不再算作打开着的终端: 下面还要等浏览器关闭连接
	http_finish();
}
