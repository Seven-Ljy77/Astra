# 来源: 本项目原创。GPL v2。
# 网页终端服务端的测试客户端 (由 codetest.sh 运行): 用标准库按 RFC 6455 连接 code, 代替浏览器里的终端
# 用法: python3 -I scripts/wsterm.py 端口 test       依次检查各项, 返回失败项数
#       python3 -I scripts/wsterm.py 端口 hold 秒数   打开一个终端, 在里面起后台任务, 保持连接 (测试code退出时的清理)
#       python3 -I scripts/wsterm.py 端口 cwd 目录    检查新终端的起始目录
import base64, hashlib, os, re, socket, struct, sys, time, urllib.request

port = int(sys.argv[1])
fails = 0


def check(name, ok, got=""):
    global fails
    if ok:
        print("[ ok ]", name, flush=True)
    else:
        fails += 1
        print("[FAIL] %s: %r" % (name, got[-300:]), flush=True)


def request(headers):
    s = socket.create_connection(("127.0.0.1", port), timeout=30)
    s.sendall(("GET /term HTTP/1.1\r\n" + "".join("%s: %s\r\n" % h for h in headers) + "\r\n").encode())
    head = b""
    while b"\r\n\r\n" not in head:
        c = s.recv(1)
        if not c:
            break
        head += c
    return s, head.decode("latin-1")


def upgrade_headers(host=None, origin=None, key=None):
    host = host or "localhost:%d" % port
    return [("Host", host), ("Origin", origin or "http://" + host), ("Upgrade", "websocket"),
            ("Connection", "Upgrade"), ("Sec-WebSocket-Version", "13"),
            ("Sec-WebSocket-Key", key or base64.b64encode(os.urandom(16)).decode())]


class Terminal:
    def __init__(self):
        key = base64.b64encode(os.urandom(16)).decode()
        self.s, head = request(upgrade_headers(key=key))
        want = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.accepted = head.startswith("HTTP/1.1 101") and ("Sec-WebSocket-Accept: " + want) in head
        self.buf, self.text, self.closed = b"", "", False

    def frame(self, op, data):
        mask = os.urandom(4)
        head = bytes([0x80 | op])
        head += bytes([0x80 | len(data)]) if len(data) < 126 else b"\xfe" + struct.pack(">H", len(data))
        self.s.sendall(head + mask + bytes(c ^ mask[i % 4] for i, c in enumerate(data)))

    def type(self, text):
        data = text.encode()
        for i in range(0, len(data), 4000):
            self.frame(2, data[i:i + 4000])

    def resize(self, rows, cols):
        self.frame(1, b"%d %d" % (rows, cols))

    def read(self, timeout):
        """收一批数据, 把完整的帧接到text上"""
        self.s.settimeout(timeout)
        try:
            more = self.s.recv(4096)
        except socket.timeout:
            return
        except OSError:
            more = b""
        if not more:
            self.closed = True
            return
        self.buf += more
        while len(self.buf) >= 2:
            op, n, off = self.buf[0] & 15, self.buf[1] & 127, 2
            if n == 126:
                if len(self.buf) < 4:
                    return
                n, off = struct.unpack(">H", self.buf[2:4])[0], 4
            if len(self.buf) < off + n:
                return
            data, self.buf = self.buf[off:off + n], self.buf[off + n:]
            if op == 8:
                self.closed = True
                self.close()     # 和浏览器一样: 回一个关闭帧
            else:
                self.text += data.decode("utf-8", "replace")

    def expect(self, pattern, limit=30):
        """等到输出里出现pattern(正则), 返回匹配到的那部分及之前的内容, 并从缓冲里去掉; 超时返回None"""
        end = time.time() + limit
        while True:
            m = re.search(pattern, self.text)
            if m:
                got, self.text = self.text[:m.end()], self.text[m.end():]
                return got
            if self.closed or time.time() > end:
                return None
            self.read(0.2)

    def close(self):
        try:
            self.frame(8, b"\x03\xe8")
            self.s.close()
        except OSError:
            pass


PROMPT = r"(^|\n)/home \$ "   # 不匹配行编辑时重画的提示符 (前面只有\\r)


def test():
    for name, headers, status in [
            ("without Origin", [h for h in upgrade_headers() if h[0] != "Origin"], "403"),
            ("from another origin", upgrade_headers(origin="http://evil.example"), "403"),
            ("from another port", upgrade_headers(origin="http://localhost:1"), "403"),
            ("with another host name", upgrade_headers(host="evil.example"), "403"),
            ("without Upgrade", [h for h in upgrade_headers() if h[0] != "Upgrade"], "400")]:
        s, head = request(headers)
        check("a terminal %s is refused" % name, head.split()[1:2] == [status], head)
        s.close()

    a = Terminal()
    check("WebSocket handshake", a.accepted)
    check("a shell prompt", a.expect(PROMPT) is not None, a.text)
    a.type('echo he"ll"o\r')
    check("run a command", a.expect(r"\nhello\s") is not None, a.text)
    a.expect(PROMPT)
    a.type("ech\t x y\r")
    check("Tab completion", a.expect(r"\nx y\s") is not None, a.text)
    a.expect(PROMPT)

    a.type("python\r")
    check("Python interactive mode", a.expect(">>> ") is not None, a.text)
    a.type("print(6*7)\r")
    check("evaluate an expression", a.expect(r"42[\s\S]*>>> ") is not None, a.text)
    a.type("while True:\r    pass\r\r")
    time.sleep(1)
    a.type("\x03")
    check("Ctrl-C stops a Python loop", a.expect(r"KeyboardInterrupt[\s\S]*>>> ") is not None, a.text)
    a.type("x = input()\r")
    a.type("typed while it runs\r")
    a.type("print(x.upper())\r")
    check("type while a program is running", a.expect("TYPED WHILE IT RUNS") is not None, a.text)
    a.expect(">>> ")
    a.type("\x04")
    check("Ctrl-D leaves Python", a.expect(PROMPT) is not None, a.text)

    b = Terminal()
    b.expect(PROMPT)
    a.type("sleep 1000\r")
    b.type("sleep 1000\r")
    time.sleep(1)
    a.type("\x1a")
    check("Ctrl-Z stops the job", a.expect(r"Stopped[\s\S]*" + PROMPT) is not None, a.text)
    a.type("fg\r")
    time.sleep(1)
    a.type("\x03")
    check("fg, then Ctrl-C", a.expect(PROMPT) is not None, a.text)
    check("the other terminal is not affected", b.expect(PROMPT, 1) is None, b.text)
    b.type("\x03")
    check("until Ctrl-C is typed there", b.expect(PROMPT) is not None, b.text)

    lines = "".join("line %04d abcdefghijklmnopqrstuvwxyz\r" % i for i in range(300))
    a.type("cat > pasted.txt\r")
    time.sleep(1)
    a.type(lines + "\x04")
    check("paste 11 KB into cat", a.expect(PROMPT, 90) is not None, a.text)
    got = urllib.request.urlopen("http://127.0.0.1:%d/fs/home/pasted.txt" % port, timeout=30).read()
    check("nothing of the paste is lost", got == lines.replace("\r", "\n").encode(), "%d bytes" % len(got))

    a.type("cat pasted.txt\r")
    out = a.expect(PROMPT, 60)
    check("11 KB of output", out is not None and out.count("abcdefghij") >= 300, a.text)

    a.type("exit\r")
    end = time.time() + 20
    while not a.closed and time.time() < end:
        a.read(0.2)
    check("leaving the shell closes the connection", a.closed, a.text)

    time.sleep(3)   # 服务端的会话进程收到回应后才清理完, 在那之前仍占一个名额 (机器慢时会撞上)
    more = [Terminal() for _ in range(3)]
    ready = all(t.expect(PROMPT) is not None for t in more)
    check("four terminals at once", ready, " / ".join(t.text for t in more))
    extra = Terminal()
    check("a fifth one is refused", extra.expect("too many terminals") is not None, extra.text)
    for t in more + [a, b, extra]:
        t.close()


def hold(seconds):
    t = Terminal()
    t.expect(PROMPT)
    t.type("sleep 1000 &\r")
    t.expect(PROMPT)
    t.type("sleep 999\r")
    time.sleep(1)
    print("holding", flush=True)
    end = time.time() + seconds
    while not t.closed and time.time() < end:
        t.read(0.2)
    print("closed" if t.closed else "still open", flush=True)


if sys.argv[2] == "cwd":
    t = Terminal()
    if t.expect(r"(^|\n)" + re.escape(sys.argv[3]) + r" \$ ", 8) is not None:
        print("ok")
    t.close()
    sys.exit()
if sys.argv[2] == "test":
    test()
    sys.exit(min(fails, 100))
hold(int(sys.argv[3]))
