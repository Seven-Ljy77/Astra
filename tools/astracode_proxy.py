#!/usr/bin/env python3
# 来源: 本项目原创。GPL v2。
"""astracode 的宿主机代理: 接收 Astra 发来的 HTTP 请求, 用 HTTPS 转发给模型服务。

这是 Astra 缺少 TLS 时的临时策略, 不属于操作系统本身, 也不会放进磁盘映像。
模型服务只接受 https, 而 Astra 的网络只到 TCP 和 HTTP, 所以由宿主机代为加密。
等 Astra 自己支持 TLS 以后, astracode 可以直接连接模型服务, 这个程序就不再需要。

    Astra: astracode --http--> 宿主机: 本程序 --https--> 模型服务

用法: python3 tools/astracode_proxy.py [-p 端口]      (或 make proxy)

- 服务地址和密钥都由 astracode 在请求头中给出 (来自 /etc/astracode.conf), 本程序不保存也不打印它们。
- 只监听 127.0.0.1; Astra 里的 10.0.2.2 就是宿主机的 127.0.0.1。
- 只用 Python 标准库。
"""
import argparse
import http.server
import json
import time
import urllib.error
import urllib.request

UPSTREAM_TIMEOUT = 300          # 等待模型回答的最长秒数
MAX_BODY = 4 * 1024 * 1024      # 请求正文的上限


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        start = time.time()
        try:
            status, body = self.forward()
        except urllib.error.HTTPError as e:         # 模型服务返回了错误 (例如密钥不对): 原样交给 astracode
            status, body = e.code, e.read()
        except Exception as e:                      # 连不上、超时、地址不合法
            reason = getattr(e, "reason", None) or e
            status, body = 502, json.dumps({"error": {"message": "proxy: %s" % reason}}).encode()
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:                             # 用户在等待时按了 Esc, astracode 已经断开
            status = "cancelled"
        print("%s  %s  %.1fs  %d bytes" % (time.strftime("%H:%M:%S"), status, time.time() - start, len(body)), flush=True)

    def forward(self):
        length = int(self.headers.get("Content-Length") or 0)
        if not 0 < length <= MAX_BODY:
            raise ValueError("bad Content-Length")
        data = self.rfile.read(length)              # 先读完再检查: 没有读完就关闭连接, 对方可能收不到错误说明
        base = self.headers.get("X-Base-URL", "")
        if not base.startswith(("https://", "http://")):
            raise ValueError("BASE_URL must start with https:// or http://")
        request = urllib.request.Request(base.rstrip("/") + "/chat/completions", data=data, headers={
            "Content-Type": "application/json",
            "Authorization": self.headers.get("Authorization", ""),
            "User-Agent": "astracode",
        })
        with urllib.request.urlopen(request, timeout=UPSTREAM_TIMEOUT) as answer:
            return answer.status, answer.read()

    def log_message(self, *args):                   # 改为在 do_POST 中每个请求打印一行
        pass


def main():
    parser = argparse.ArgumentParser(description="astracode 的宿主机代理 (HTTP -> HTTPS)")
    parser.add_argument("-p", "--port", type=int, default=8100, help="监听的端口 (默认 8100)")
    server = http.server.ThreadingHTTPServer(("127.0.0.1", parser.parse_args().port), Handler)
    server.daemon_threads = True
    print("astracode proxy: listening on 127.0.0.1:%d, press Ctrl-C to stop" % server.server_port, flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print()


if __name__ == "__main__":
    main()
