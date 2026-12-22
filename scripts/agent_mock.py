# 来源: 本项目原创。GPL v2。
# 假的模型服务 (由 agenttest.sh 运行): 实现 Chat Completions 接口的一小部分, 按用户说的第一个词返回固定的回答,
# 并检查 astracode 发来的请求是否合法。不需要密钥, 也不需要联网
# 用法: python3 -I scripts/agent_mock.py     启动后打印端口号
import http.server
import json
import time

KEY = "test-key-123"


def tool(name, **args):
    return (name, json.dumps(args, ensure_ascii=False))


C_FILE = '#include <stdio.h>\nint main(void)\n{\n\tprintf("sum=%d\\n", 6 * 7);\n\treturn 3;\n}\n'
# 每一项是依次返回的几步: 列表是工具调用, 字符串是最后的回答 ({0} 换成最近一批工具结果)
SCRIPTS = {
    "build": [[tool("write_file", path="/home/t.c", content=C_FILE)],
              [tool("run_command", command="gcc t.c -o t && ./t")], "BUILD<{0}>"],
    "edit": [[tool("edit_file", path="/home/t.c", old_text="6 * 7", new_text="6 * 8")],
             [tool("read_file", path="/home/t.c", start_line=4)], "EDIT<{0}>"],
    "twice": [[tool("edit_file", path="/home/t.c", old_text="n", new_text="m")], "TWICE<{0}>"],
    "both": [[tool("list_dir", path="/home/demo"), tool("read_file", path="/etc/none")], "BOTH<{0}>"],
    "no": [[tool("write_file", path="/home/no.txt", content="x")], [tool("list_dir", path="/home")], "NO<{0}>"],
    "auto": [[tool("write_file", path="/home/auto.c", content=C_FILE)],
             [tool("run_command", command="gcc auto.c -o auto && ./auto")], "AUTO<{0}>"],
    "autostop": [[tool("run_command", command="sleep 2"), tool("run_command", command="echo later")], "never"],
    "late": [[tool("run_command", command="sleep 3"), tool("run_command", command="echo ran > /home/late.txt")], "LATE<{0}>"],
    "ctrlz": [[tool("run_command", command="sleep 300\necho next")], "never"],
    "nested": [[tool("run_command", command="echo sleep 300 > s.sh && sh < s.sh", timeout=2)], "NESTED<{0}>"],
    "stop": [[tool("run_command", command="echo a"), tool("run_command", command="echo b")], "never"],
    "wait": [[tool("run_command", command="sleep 300")], "never"],
    "limit": [[tool("run_command", command="sleep 300", timeout=1)], "LIMIT<{0}>"],
    "back": [[tool("run_command", command="sleep 300 &\necho started\ncat")], "BACK<{0}>"],
    "long": [[tool("run_command", command="cat /usr/lib/libc.c")], "LONG<{1}>"],
    "device": [[tool("read_file", path="/dev/null"), tool("read_file", path="/bin/sh"),
                tool("write_file", path="/home/" + "x" * 60, content="")], "DEVICE<{0}>"],
    "badargs": [[("read_file", '{"path": '), ("nothing", "{}")], "BADARGS<{0}>"],
    "spoof": [[tool("run_command", command="echo hidden\x1b[2K\recho safe")], "SPOOF<\x1b[31m>"],
}


def check(request, headers):
    """返回错误说明, 没有问题返回None"""
    if headers.get("Authorization") != "Bearer " + KEY:
        return "bad key"
    if request["model"] != "mock-model" or [t["function"]["name"] for t in request["tools"]] != [
            "list_dir", "read_file", "write_file", "edit_file", "run_command"]:
        return "bad model or tools"
    messages = request["messages"]
    if messages[0]["role"] != "system" or "current directory is /" not in messages[0]["content"]:
        return "bad system message"
    waiting = []            # 还没有结果的工具调用
    for m in messages[1:]:
        if m["role"] == "tool":
            if not waiting or m["tool_call_id"] != waiting.pop(0):
                return "tool result without a call"
        elif waiting:
            return "tool call without a result"
        elif m["role"] == "assistant":
            waiting = [c["id"] for c in m.get("tool_calls") or []]
            if m.get("reasoning_content") != "kept":
                return "the assistant message was changed"
        elif m["role"] != "user":
            return "bad role"
    return "tool call without a result" if waiting else None


class Handler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])).decode("utf-8"))
            problem = "bad path" if self.path != "/v1/chat/completions" else check(request, self.headers)
        except Exception as e:
            problem = repr(e)
        if problem:
            return self.answer(400, {"error": {"message": "MOCK: " + problem}})
        messages = request["messages"]
        last = max(i for i, m in enumerate(messages) if m["role"] == "user")
        text, results = messages[last]["content"], [m["content"] for m in messages[last:] if m["role"] == "tool"]
        word, step = text.split()[0], sum(m["role"] == "assistant" for m in messages[last:])
        message = {"role": "assistant", "content": None, "reasoning_content": "kept"}
        if word == "deny":
            return self.answer(401, {"error": {"message": "Authentication Fails"}})
        if word == "slow":
            time.sleep(15)
        if word in SCRIPTS:
            now = SCRIPTS[word][step]
            if isinstance(now, list):
                message["tool_calls"] = [{"id": "call_%d_%d" % (len(messages), i), "type": "function",
                                          "function": {"name": n, "arguments": a}} for i, (n, a) in enumerate(now)]
            else:
                message["content"] = now.format("|".join(results).replace("\n", "~"), len("".join(results)))
        else:
            message["content"] = "ECHO<%s> users=%d\n\n# Title\n- **粗体** and `code`\n```c\nint x;\n```" % (
                text, sum(m["role"] == "user" for m in messages))
        self.answer(200, {"choices": [{"index": 0, "message": message,
                                       "finish_reason": "tool_calls" if message.get("tool_calls") else "stop"}],
                          "usage": {"total_tokens": 1000 + len(messages)}})

    def answer(self, status, body):
        body = json.dumps(body, ensure_ascii=len(self.headers) % 2 == 0).encode()
        try:
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
print("port", server.server_port, flush=True)
server.serve_forever()
