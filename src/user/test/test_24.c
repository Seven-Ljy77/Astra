/*
 * 来源: 本项目原创，拓展十八的测试。GPL v2。
 */
/*
	测试二十四 (Astra拓展十八) 伪终端
	行编辑与回显、原始模式、Ctrl-C/Ctrl-Z只影响自己的终端、多个终端互不影响、窗口大小与SIGWINCH、
	缓冲区写满、主端关闭时的SIGHUP、会话首进程退出、强制结束、资源归还、非法参数
*/
#include "help.h"

static int fails = 0;

static void check(int cond, char *what)
{
	fprintf(STDOUT, cond ? "[ ok ] %s\n" : "[FAIL] %s\n", what);
	if (!cond)
		fails++;
}

#define MAX_OPEN 4
static int masters[MAX_OPEN] = {-1, -1, -1, -1};

typedef struct {
	int pid, m, slot;
} term_t;

/* 新建一个终端, 在里面运行body: 子进程是会话首进程和前台进程组, 0/1/2是从端; body的返回值是退出码 */
static term_t start(int (*body)(void))
{
	term_t t = {-1, -1, -1};
	uint32 fds[2];
	if (sys_openpty(fds) != 0)
		return t;
	int pid = (int)sys_fork();
	if (pid == 0) {
		for (int i = 0; i < MAX_OPEN; i++)
			if (masters[i] >= 0)
				sys_close(masters[i]);
		sys_close(fds[0]);
		sys_setpgid(0, 0);
		if (sys_ttyctl(fds[1], TTY_SETCTTY, 0) != 0)
			sys_exit(99);
		sys_tcsetpgrp((int)sys_getpid());
		for (int fd = 0; fd < 3; fd++)
			sys_dup2(fds[1], fd);
		sys_close(fds[1]);
		sys_exit(body());
	}
	sys_close(fds[1]);
	t.pid = pid;
	t.m = (int)fds[0];
	for (int i = 0; i < MAX_OPEN; i++)
		if (masters[i] < 0) {
			masters[i] = t.m;
			t.slot = i;
			break;
		}
	return t;
}

static void hang_up(term_t *t)
{
	if (t->m >= 0) {
		sys_close(t->m);
		masters[t->slot] = -1;
		t->m = -1;
	}
}

static int wait_exit(term_t *t)
{
	uint32 st = 0;
	if (sys_waitpid(t->pid, &st, 0) != t->pid)
		return -1000;
	return (int)st;
}

/* 从主端读到的内容; expect读到包含want为止 (读到结束返回0), 找到的部分和它之前的内容随即丢弃 */
static char got[2048];
static int got_len;

static int find(char *want)
{
	int n = strlen(want);
	for (int i = 0; i + n <= got_len; i++)
		if (strncmp(got + i, want, n) == 0)
			return i + n;
	return -1;
}

static int expect(term_t *t, char *want)
{
	int end;
	while ((end = find(want)) < 0) {
		if (got_len > (int)sizeof(got) / 2) { // 只保留后面一半
			memmove(got, got + got_len - 512, 512);
			got_len = 512;
		}
		int n = (int)sys_read(t->m, sizeof(got) - got_len, got + got_len);
		if (n <= 0)
			return 0;
		got_len += n;
	}
	memmove(got, got + end, got_len - end);
	got_len -= end;
	return 1;
}

static void send(term_t *t, char *s)
{
	sys_write(t->m, strlen(s), s);
}

/* 读到文件结束, 返回总字节数 */
static int drain(term_t *t)
{
	int n, total = got_len;
	got_len = 0;
	while ((n = (int)sys_read(t->m, sizeof(got), got)) > 0)
		total += n;
	return total;
}

static void say(char *s)
{
	sys_write(STDOUT, strlen(s), s);
}

/* ---- 终端里运行的部分 ---- */

static int echo_lines(void) // 逐行读入, 原样加上<>写回; Ctrl-D结束
{
	char line[64];
	int n;
	say("ready.");
	while ((n = (int)sys_read(STDIN, sizeof(line) - 1, line)) > 0) {
		line[n - 1] = 0;
		fprintf(STDOUT, "<%s>", line);
	}
	say("eof.");
	return 7;
}

static int raw_bytes(void) // 原始模式下把收到的字节用数值报告出来, 'q'结束
{
	uint8 c;
	sys_consmode(1);
	say("ready.");
	while (sys_read(STDIN, 1, &c) == 1 && c != 'q')
		fprintf(STDOUT, "(%d)", c);
	return 0;
}

static int sleeper(void)
{
	say("ready.");
	for (;;)
		sys_sleep(10);
	return 0;
}

static int background_reader(void)
{
	int pid = (int)sys_fork();
	if (pid == 0) {
		char c;
		sys_setpgid(0, 0);
		sys_read(STDIN, 1, &c);
		sys_exit(0);
	}
	sys_setpgid(pid, pid);
	uint32 st = 0;
	int ok = sys_waitpid(pid, &st, WAIT_UNTRACED) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTTIN;
	sys_kill(pid, SIGKILL);
	sys_waitpid(pid, NULL, 0);
	return ok ? 0 : 1;
}

static int ignores_hup(void) // 忽略SIGHUP: 挂断之后读到结束、写不出去
{
	char c;
	signal(SIGHUP, SIG_IGN);
	say("ready.");
	int r = (int)sys_read(STDIN, 1, &c);
	int w = (int)sys_write(STDOUT, 1, "x");
	return r == 0 && w == 0 ? 5 : 6;
}

static int stubborn(void) // 忽略SIGHUP, 一直运行
{
	signal(SIGHUP, SIG_IGN);
	say("ready.");
	for (;;)
		sys_sleep(10);
	return 0;
}

static int leaves_child(void) // 首进程退出, 后台的子进程还占着从端
{
	if (sys_fork() == 0) {
		signal(SIGHUP, SIG_IGN);
		sys_sleep(20);
		sys_exit(0);
	}
	say("bye.");
	return 0;
}

static volatile int winched;
static void on_winch(int sig) { winched = 1; }

static int window(void)
{
	char c;
	int size = sys_ttyctl(STDOUT, TTY_GWINSZ, 0);
	fprintf(STDOUT, "size %d %d.", size >> 16, size & 0xffff);
	signal(SIGWINCH, on_winch);
	say("ready.");
	sys_read(STDIN, 1, &c); // 被SIGWINCH打断
	size = sys_ttyctl(STDIN, TTY_GWINSZ, 0);
	fprintf(STDOUT, "winch %d size %d %d.", winched, size >> 16, size & 0xffff);
	return 0;
}

static int dev_files(void) // /dev/stdout、/dev/stderr指向自己的终端, 没有ERROR:前缀
{
	int out = (int)sys_open("/dev/stdout", OPEN_WRITE), err = (int)sys_open("/dev/stderr", OPEN_WRITE);
	sys_write(out, 4, "out.");
	sys_write(err, 4, "err.");
	file_stat_t st;
	return sys_fstat(STDIN, &st) == 0 && st.type == TYPE_DIVICE ? 0 : 1;
}

static int waits(void)
{
	sys_consmode(1);
	int none = sys_cons_wait(2);
	say("ready.");
	int some = sys_cons_wait(100);
	return none == 0 && some > 0 ? 0 : 1;
}

#define BIG 100000

static int big_output(void)
{
	static char block[1000];
	for (int i = 0; i < BIG / 1000; i++) {
		for (int k = 0; k < 1000; k++)
			block[k] = (char)('a' + (i + k) % 26);
		if (sys_write(STDOUT, 1000, block) != 1000)
			return 1;
	}
	return 0;
}

static int big_input(void) // 原始模式下收5000字节, 一个都不能少
{
	static char buf[64];
	int have = 0, n, bad = 0;
	sys_consmode(1);
	say("ready.");
	sys_sleep(3); // 让发送方先把缓冲区写满
	while (have < 5000 && (n = (int)sys_read(STDIN, sizeof(buf), buf)) > 0)
		for (int i = 0; i < n; i++, have++)
			bad += buf[i] != 'A' + have % 23;
	return have == 5000 && bad == 0 ? 0 : 1;
}

/* ---- 测试 ---- */

static void test_line_editing(void)
{
	term_t t = start(echo_lines);
	check(t.pid > 0 && expect(&t, "ready."), "openpty, fork and controlling terminal");
	send(&t, "ab\x7f" "c\r");
	check(expect(&t, "ab\b \bc\n<ac>"), "line editing and echo");
	send(&t, "junk\x15" "ok\r");
	check(expect(&t, "<ok>"), "Ctrl-U erases the line");
	send(&t, "\x04");
	check(expect(&t, "eof.") && wait_exit(&t) == 7, "Ctrl-D is end of file");
	check(drain(&t) == 0, "master reads end of file after the session leader exits");
	hang_up(&t);
}

static void test_raw(void)
{
	term_t t = start(raw_bytes);
	expect(&t, "ready.");
	send(&t, "\x03\x1a\r\x7f");
	check(expect(&t, "(3)(26)(10)(127)"), "raw mode passes control bytes through, no echo");
	send(&t, "q");
	wait_exit(&t);
	hang_up(&t);
}

static void test_signals(void)
{
	term_t a = start(sleeper), b = start(sleeper);
	check(expect(&a, "ready.") && expect(&b, "ready."), "two terminals");
	send(&a, "\x03");
	check(wait_exit(&a) == 128 + SIGINT, "Ctrl-C interrupts the foreground group of its terminal");
	check(expect(&a, "^C\n"), "Ctrl-C is echoed");
	sys_sleep(2);
	check(sys_waitpid(b.pid, NULL, WAIT_NOHANG) == 0, "the other terminal is not affected");
	send(&b, "\x1a");
	uint32 st = 0;
	check(sys_waitpid(b.pid, &st, WAIT_UNTRACED) == b.pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTSTP,
	      "Ctrl-Z stops the foreground group");
	sys_kill(b.pid, SIGCONT);
	send(&b, "\x03");
	check(wait_exit(&b) == 128 + SIGINT, "it continues and can be interrupted");
	hang_up(&a);
	hang_up(&b);
}

static void test_separate(void)
{
	term_t a = start(echo_lines), b = start(echo_lines);
	expect(&a, "ready.");
	expect(&b, "ready.");
	send(&a, "fir");
	send(&b, "second\r");
	check(expect(&b, "second\n<second>"), "input goes to its own terminal");
	send(&a, "st\r");
	check(expect(&a, "first\n<first>"), "a half typed line is kept per terminal");
	hang_up(&a);
	hang_up(&b);
	check(wait_exit(&a) == 128 + SIGHUP && wait_exit(&b) == 128 + SIGHUP, "closing the master sends SIGHUP");
}

static void test_job_control(void)
{
	term_t t = start(background_reader);
	check(wait_exit(&t) == 0, "a background process reading the terminal gets SIGTTIN");
	hang_up(&t);
}

static void test_hangup(void)
{
	term_t t = start(ignores_hup);
	expect(&t, "ready.");
	hang_up(&t);
	check(wait_exit(&t) == 5, "after hang up: read returns end of file, write fails");

	t = start(stubborn);
	expect(&t, "ready.");
	check(sys_ttyctl(t.m, TTY_SIGNAL, 0) == 1 && sys_ttyctl(t.m, TTY_SIGNAL, SIGKILL) == 1 && wait_exit(&t) == 128 + SIGKILL,
	      "TTY_SIGNAL counts and kills processes that ignore SIGHUP");
	hang_up(&t);

	t = start(leaves_child);
	expect(&t, "bye.");
	uint64 before = sys_uptime();
	drain(&t);
	check(sys_uptime() - before < 15, "leader exit ends the terminal although a child holds it");
	wait_exit(&t);
	check(sys_write(t.m, 1, "x") == (uint32)-1, "writing to a finished terminal fails");
	sys_ttyctl(t.m, TTY_SIGNAL, SIGKILL);
	hang_up(&t);
}

static void test_window(void)
{
	term_t t = start(window);
	check(expect(&t, "size 24 80.ready."), "default window size 24x80");
	sys_sleep(2);
	check(sys_ttyctl(t.m, TTY_SWINSZ, 40 << 16 | 132) == 0, "change the window size");
	check(expect(&t, "winch 1 size 40 132."), "SIGWINCH and the new size");
	wait_exit(&t);
	hang_up(&t);
}

static void test_misc(void)
{
	term_t t = start(dev_files);
	check(expect(&t, "out.err.") && wait_exit(&t) == 0, "/dev/stdout and /dev/stderr are the own terminal");
	hang_up(&t);

	t = start(waits);
	expect(&t, "ready.");
	send(&t, "k");
	check(wait_exit(&t) == 0, "cons_wait times out and wakes on input");
	hang_up(&t);
}

static void test_buffers(void)
{
	term_t t = start(big_output);
	static char in[1500];
	int n, total = 0, bad = 0;
	sys_sleep(3); // 输出缓冲区写满, 写者等待
	while ((n = (int)sys_read(t.m, sizeof(in), in)) > 0)
		for (int i = 0; i < n; i++, total++)
			bad += in[i] != 'a' + (total / 1000 + total % 1000) % 26;
	check(total == BIG && bad == 0 && wait_exit(&t) == 0, "100000 bytes of output, nothing lost");
	hang_up(&t);

	t = start(big_input);
	expect(&t, "ready.");
	static char big[5000];
	for (int i = 0; i < 5000; i++)
		big[i] = (char)('A' + i % 23);
	int sent = 0, idle = 0;
	while (sent < 5000 && idle < 100) {
		n = (int)sys_write(t.m, 5000 - sent, big + sent);
		if (n < 0)
			break;
		idle = n == 0 ? idle + 1 : 0;
		sent += n;
	}
	check(sent == 5000 && wait_exit(&t) == 0, "5000 bytes of input in raw mode, nothing lost");
	hang_up(&t);

	t = start(sleeper);
	expect(&t, "ready.");
	for (int i = 0; i < 1000; i++)
		big[i] = 'z';
	for (int i = 0; i < 3; i++)
		sys_write(t.m, 1000, big); // 远超过缓冲区, 没有换行; 同时不读回显也不能卡住
	send(&t, "\x03");
	check(wait_exit(&t) == 128 + SIGINT, "Ctrl-C works with a full input buffer");
	hang_up(&t);
}

static void test_resources(void)
{
	uint32 fds[2], held[8];
	int rounds = 0;
	for (int i = 0; i < 200; i++) {
		if (sys_openpty(fds) != 0)
			break;
		sys_close(fds[i % 2]);
		sys_close(fds[1 - i % 2]);
		rounds++;
	}
	check(rounds == 200, "open and close 200 times, either end first");

	/* 一个进程的文件描述符不够装8对, 所以分给几个子进程持有 */
	uint32 up[2], down[2];
	sys_pipe(up);
	sys_pipe(down);
	int kids[4], total = 0;
	for (int k = 0; k < 4; k++) {
		if ((kids[k] = (int)sys_fork()) == 0) {
			char n = 0, c;
			sys_close(down[1]);
			while (n < 2 && sys_openpty(held) == 0)
				n++;
			sys_write(up[1], 1, &n);
			sys_read(down[0], 1, &c);
			sys_exit(0);
		}
		char n = 0;
		sys_read(up[0], 1, &n);
		total += n;
	}
	check(total == 8 && sys_openpty(fds) != 0, "8 pseudo terminals, then openpty fails");
	sys_close(down[1]);
	for (int k = 0; k < 4; k++)
		sys_waitpid(kids[k], NULL, 0);
	sys_close(down[0]);
	sys_close(up[0]);
	sys_close(up[1]);
	check(sys_openpty(fds) == 0, "they are returned when the holders exit");
	sys_close(fds[0]);
	sys_close(fds[1]);

	int bad = 0;
	for (int i = 0; i < 20; i++)
		bad += sys_openpty((uint32 *)0x3ffffff000ul) != -1;
	check(bad == 0 && sys_openpty(fds) == 0, "openpty with a bad address fails without leaking");
	check(sys_ttyctl(fds[0], TTY_SETCTTY, 0) == -1 && sys_ttyctl(fds[1], TTY_SIGNAL, 0) == -1 &&
	      sys_ttyctl(99, TTY_GWINSZ, 0) == -1 && sys_ttyctl(fds[1], 1234, 0) == -1 &&
	      sys_ttyctl(fds[0], TTY_SWINSZ, 0) == -1, "invalid ttyctl requests fail");
	sys_close(fds[0]);
	sys_close(fds[1]);
}

void main(int argc, char *argv[])
{
	test_line_editing();
	test_raw();
	test_signals();
	test_separate();
	test_job_control();
	test_hangup();
	test_window();
	test_misc();
	test_buffers();
	test_resources();
	fprintf(STDOUT, fails ? "%d checks failed\n" : "all checks passed\n", fails);
	sys_exit(fails ? 1 : 0);
}
