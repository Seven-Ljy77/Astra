#!/usr/bin/env python3
# 来源: 本项目原创。GPL v2。
"""演示脚本 (make demo): 启动 QEMU, 按 docs/demo.md 的顺序在 Astra 的 shell 里输入命令并显示输出

    make demo               全部场景
    make demo SCENE=4       只演示一个场景; SCENE="1 3 7" 演示几个
    make demo RUST=0        没有安装 Rust 时使用, 跳过需要网络的场景 7~9

每条命令都检查输出是否符合预期, 有不符合的返回 1, 所以它同时是一个冒烟测试。
构建结果与磁盘放在 target/demo* 下, 不影响 make run 的磁盘。去掉控制字符的完整记录保存在
target/demo/transcript.txt, docs/demo.md 中的输出即取自它。
"""
import argparse
import http.server
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TTY = sys.stdout.isatty()
PROMPT = r"(?:^|(?<=[\r\n]))/\S* \$ "
CTRL_C, CTRL_D, CTRL_Z = "\x03", "\x04", "\x1a"
PUBLIC = "www.baidu.com"

# 场景 4、5 写入 Astra 的程序 (vim 截图用的也是这两个)
PRIMES_C = """\
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    for (int n = 100; n <= 1000000; n *= 10) {
        char *composite = calloc(n + 1, 1);
        int count = 0;
        for (int i = 2; i <= n; i++) {
            if (composite[i])
                continue;
            count++;
            for (long j = (long)i * i; j <= n; j += i)
                composite[j] = 1;
        }
        printf("%8d: %6d primes, n/ln(n) = %.1f\\n", n, count, n / log(n));
        free(composite);
    }
    return 0;
}
"""
DIGITS_PY = """\
from collections import Counter

def fib():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b

gen = fib()
print("fibonacci:", [next(gen) for _ in range(12)])

big = 2 ** 1000
print("2 ** 1000 has", len(str(big)), "digits")
for digit, times in Counter(str(big)).most_common(3):
    print(f"digit {digit} appears {times} times")
"""

transcript = []
failures = []
checks = 0


def emit(text):
    """显示一段文字, 同时记入 transcript"""
    transcript.append(text)
    sys.stdout.write(text)
    sys.stdout.flush()


def say(text):
    emit("\n\033[36m# " + text + "\033[0m\n" if TTY else "\n# " + text + "\n")


def title(number, text):
    line = f"===== 场景 {number}  {text} ====="
    emit(f"\n\n\033[1;33m{line}\033[0m\n" if TTY else f"\n\n{line}\n")


def check(what, ok):
    global checks
    checks += 1
    if not ok:
        failures.append(what)
        emit(f"\n[与预期不符] {what}\n")
    return ok


def pause(seconds):
    """给人看的停顿; 输出不是终端时 (例如 CI) 不停顿"""
    if TTY:
        time.sleep(seconds)


def make_env():
    # 不把外层 make 的参数 (SCENE、jobserver) 传给内层
    return {k: v for k, v in os.environ.items() if k not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL")}


def make(*args):
    """运行 make; 失败时打印输出的最后部分并退出"""
    r = subprocess.run(["make", "-s", *args], cwd=ROOT, env=make_env(),
                       stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.exit("构建失败: make " + " ".join(args) + "\n" + r.stdout.decode(errors="replace")[-3000:])


class Astra:
    """一个运行中的 QEMU; 串口接在管道上, 由一个线程不断读取"""

    def __init__(self, *args, show):
        self.text, self.show = "", show
        self.lock = threading.Lock()
        self.proc = subprocess.Popen(["make", "-s", *args], cwd=ROOT, env=make_env(), start_new_session=True,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        running.append(self)
        if not self.wait(PROMPT, 0, 60):
            tail = self.text[-2000:]
            self.kill()
            sys.exit("Astra 没有启动到 shell, 输出的最后部分:\n" + tail)

    def _read(self):
        import codecs
        decode = codecs.getincrementaldecoder("utf-8")("replace").decode
        while True:
            data = os.read(self.proc.stdout.fileno(), 4096)
            if not data:
                return
            text = decode(data)
            with self.lock:
                self.text += text
                if self.show:
                    emit(text)

    def wait(self, pattern, start, timeout):
        """等 start 之后的输出里出现 pattern"""
        end = time.time() + timeout
        while True:
            ended = not self.reader.is_alive()      # 先看是否结束再查找, 不漏掉最后的输出
            if m := re.search(pattern, self.text[start:]):
                return m
            if ended or time.time() > end:
                return None
            time.sleep(0.02)

    def send(self, text):
        self.proc.stdin.write(text.encode())
        self.proc.stdin.flush()

    def type(self, text):
        """像人一样逐个按键"""
        for ch in text:
            self.send(ch)
            pause(0.02)

    def run(self, command, expect=None, timeout=30, until=None):
        """输入一条命令, 等下一个提示符 (或 until) 出现, 返回它的输出; expect 是输出应当匹配的正则"""
        start = len(self.text)
        self.type(command)
        pause(0.3)
        self.send("\r")
        # 行编辑器每按一个键都重画提示符, 所以从回车产生的换行之后开始找
        done = self.wait(r"\n[\s\S]*?" + (until or PROMPT), start, timeout)
        output = self.text[start:].partition("\n")[2]
        ok = done is not None and (expect is None or re.search(expect, output) is not None)
        if expect is not None or not ok:
            check(command, ok)
        pause(0.7)
        return output

    def key(self, key, expect):
        """前台程序运行时按一个控制键, 等 shell 重新出现提示符"""
        start = len(self.text)
        self.send(key)
        done = self.wait(r"\n[\s\S]*?" + PROMPT, start, 20)
        check("Ctrl-" + chr(ord(key) + 64), done is not None and re.search(expect, self.text[start:]) is not None)
        pause(0.7)

    def write_file(self, name, content):
        """用 cat > 文件 写入内容, Ctrl-D 结束"""
        start = len(self.text)
        self.type("cat > " + name)
        self.send("\r")
        self.wait(r"\n", start, 10)
        time.sleep(1)                               # 等 cat 成为前台任务, 再开始输入
        for line in content.splitlines():
            before = len(self.text)
            self.send(line + "\r")
            self.wait(r"\n", before, 10)
            pause(0.05)
        start = len(self.text)
        self.send(CTRL_D)
        check("cat > " + name, self.wait(PROMPT, start, 10) is not None)
        pause(0.7)

    def mute(self):
        with self.lock:
            self.show = False

    def kill(self):
        """直接结束 QEMU, 相当于拔掉电源"""
        self.mute()
        try:
            os.killpg(self.proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        self.proc.wait()
        if self in running:
            running.remove(self)


running = []


# ---------------- 场景 ----------------

def scene_overview(vm):
    vm.run("uname -a", r"Astra .*riscv64")
    vm.run("uptime", r"up [\d.]+ s")
    vm.run("free", r"Mem +\d+")
    vm.run("df", r"virtio-disk")
    vm.run("ls /", r"bin[\s\S]*usr[\s\S]*home")
    vm.run("ps", r"update[\s\S]*sh[\s\S]*ps")


def scene_files(vm):
    say("创建、复制、改名、删除")
    vm.run("mkdir work && cd work", r"/home/work \$")
    vm.run("echo 'apple 3' > fruit.txt")
    vm.run("echo 'pear 5' >> fruit.txt")
    vm.run("cat fruit.txt", r"apple 3\s+pear 5")
    vm.run("cp fruit.txt copy.txt && mv copy.txt list.txt")
    vm.run("ls", r"fruit\.txt[\s\S]*list\.txt")
    say("管道, 以及 && : 前一条成功才执行后一条")
    vm.run("ls /bin | head -n 3", r"file")
    vm.run("cat /home/demo/sort.c | grep printf | wc", r"\d+ \d+ \d+")
    vm.run("rm list.txt && echo removed", r"^removed")
    vm.run("cat list.txt && echo never printed", r"^(?![\s\S]*never printed)[\s\S]*cannot open")
    vm.run("cd /home", r"/home \$")


def scene_jobs(vm):
    say("后台任务: 启动、查看、用进程号终止")
    out = vm.run("sleep 100 &", r"\[1\] \d+")
    pid = re.search(r"\[1\] (\d+)", out)
    vm.run("jobs", r"Running +sleep 100")
    vm.run("ps", r"sleep")
    if pid:
        vm.run("kill " + pid.group(1))
        time.sleep(0.3)
        vm.run("jobs", r"^(?![\s\S]*Running)")
    say("前台任务: Ctrl-Z 停止, bg 转到后台, fg 回到前台, Ctrl-C 结束")
    start = len(vm.text)
    vm.type("sleep 50")
    vm.send("\r")
    vm.wait(r"\n", start, 10)
    time.sleep(2)                                   # 太早按下时前台还是 shell, 它忽略 Ctrl-Z
    vm.key(CTRL_Z, r"Stopped +sleep 50")
    vm.run("bg", r"sleep 50 &")
    vm.run("jobs", r"Running +sleep 50")
    start = len(vm.text)
    vm.type("fg")
    vm.send("\r")
    vm.wait(r"\n", start, 10)
    time.sleep(2)
    vm.key(CTRL_C, r"\^C")


def scene_c(vm):
    vm.write_file("primes.c", PRIMES_C)
    vm.run("gcc primes.c -o primes -lm && ./primes", r"1000000: +78498 primes", timeout=60)


def scene_python(vm):
    vm.write_file("digits.py", DIGITS_PY)
    vm.run("python digits.py", r"302 digits[\s\S]*appears")


def power_loss(log, n):
    """在第 n 次写盘后断电, 重启后检查; 返回 (断电时 fsck, 重启后 crash check, 重启后 fsck)"""
    target = "target/demo-log" if log else "target/demo-nolog"
    args = [f"TARGET={target}", "CRASH=1", f"FSLOG={int(log)}", f"RUST={options.rust}", "HOST_RULES="]
    make(f"-j{os.cpu_count()}", "build", *args)
    make("disk", *args)
    vm = Astra("run-keep", *args, show=False)
    results = []

    def visible(command, expect, until=None):
        # 只显示这条命令, 不显示启动过程
        with vm.lock:
            vm.show = True
        out = vm.run(command, expect, until=until)
        vm.mute()
        emit("\n")
        return out

    def fsck():
        emit("\n(宿主机) $ fsck disk.img\n")
        r = subprocess.run([f"{ROOT}/{target}/mkfs/fsck", f"{ROOT}/{target}/mkfs/disk.img"], stdout=subprocess.PIPE)
        emit(r.stdout.decode())
        results.append(r.returncode == 0)

    visible(f"crash {n}", r"simulated power loss", until=r"simulated power loss[^\n]*\n")
    vm.kill()
    fsck()
    pause(1)
    say("用同一块磁盘重新启动")
    vm = Astra("run-keep", *args, show=False)
    for line in re.findall(r"^log: .*?$", vm.text.replace("\r", ""), re.M):
        emit(line + "\n")
    out = visible("crash check", r"crash-check:")
    results.append("consistent, state" in out)
    vm.kill()
    fsck()
    pause(1)
    return results


CRASH_POINT = 60


def scene_crash(_):
    say(f"有日志 (默认): 执行一组文件操作, 在第 {CRASH_POINT} 次写盘之后断电")
    check("有日志时断电后磁盘一致", power_loss(True, CRASH_POINT) == [True, True, True])
    say(f"对照: 关闭日志 (FSLOG=0), 同样在第 {CRASH_POINT} 次写盘之后断电")
    check("没有日志时出现不一致", power_loss(False, CRASH_POINT) == [False, False, False])


def scene_net(vm):
    vm.run("ifconfig", r"address 10\.0\.2\.15")
    vm.run("ping -c 3 10.0.2.2", r"3 sent, 3 received")
    say("从宿主机下载文件 (10.0.2.2 就是宿主机)")
    with tempfile.TemporaryDirectory() as www:
        with open(www + "/hello.txt", "w") as f:
            f.write("Hello Astra, this file comes from the host.\n")

        class Quiet(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *args):
                super().__init__(*args, directory=www)

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Quiet)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        vm.run(f"wget http://10.0.2.2:{server.server_port}/hello.txt", r"hello\.txt: \d+ bytes")
        server.shutdown()
        server.server_close()
    vm.run("cat hello.txt", r"comes from the host")
    # 公网取决于运行环境, 连不上只提示, 不算失败
    say("访问公网")
    if re.search(PUBLIC + r"  \d+\.", vm.run("nslookup " + PUBLIC, timeout=40)):
        if not re.search(r"[1-9]\d* received", vm.run("ping -c 3 " + PUBLIC)):
            say(f"[提示] ping {PUBLIC} 没有收到回应: 网络可能不允许 ICMP, 或宿主机的 ping_group_range 不允许, 跳过")
    else:
        say("[提示] 域名查询没有结果: 当前环境连不上公网, 跳过公网部分, 不影响其他场景")


def fetch(port, path):
    try:
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(f"http://127.0.0.1:{port}{path}", timeout=20) as r:
            return r.read()
    except OSError:
        return None


def same_page(vm, port, path, source):
    with open(os.path.join(ROOT, "src/user/sysroot", source), "rb") as f:
        ok = fetch(port, path) == f.read()
    time.sleep(0.5)                                 # 让 Astra 里打印的访问记录先显示出来
    if check(f"宿主机访问 http://localhost:{port}{path}", ok):
        say(f"已从宿主机检查: http://localhost:{port}{path} 可以访问, 内容与源文件一致")


def scene_httpd(vm):
    start = len(vm.text)
    vm.run("httpd -p 8000 . &")
    check("httpd 启动", vm.wait(r"httpd: listening on port 8000", start, 20) is not None)
    same_page(vm, ports[8000], "/Astra.html", "home/Astra.html")
    pages.append(("欢迎页", f"http://localhost:{ports[8000]}/Astra.html"))


def scene_code(vm):
    start = len(vm.text)
    vm.run("code -p 8001 . &")
    check("code 启动", vm.wait(r"code: listening on port 8001", start, 20) is not None)
    same_page(vm, ports[8001], "/", "usr/share/code/index.html")
    pages.append(("网页编辑器", f"http://localhost:{ports[8001]}/"))


SCENES = {
    1: ("系统概览", scene_overview),
    2: ("文件与文本工具", scene_files),
    3: ("进程与作业控制", scene_jobs),
    4: ("编写并运行 C 程序", scene_c),
    5: ("编写并运行 Python 程序", scene_python),
    6: ("断电恢复", scene_crash),
    7: ("网络命令", scene_net),
    8: ("网页服务器", scene_httpd),
    9: ("网页编辑器", scene_code),
}
ports, pages = {}, []


def host_port(want):
    """优先使用同号端口, 被占用时换一个空闲的"""
    for port in (want, 0):
        with socket.socket() as s:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            try:
                s.bind(("127.0.0.1", port))
                return s.getsockname()[1]
            except OSError:
                continue
    sys.exit("没有空闲端口")


def clean(text):
    """去掉控制序列; 行编辑器用 \\r 反复重画同一行, 只留最后一次"""
    text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    lines = []
    for line in text.split("\n"):
        parts = [p for p in line.split("\r") if p]
        line = parts[-1].rstrip() if parts else ""
        if not re.fullmatch(r"/\S* \$", line):          # 只有提示符的行 (后面接着说明文字)
            lines.append(line)
    return "\n".join(lines) + "\n"


def astracode_hint():
    """编程助手需要使用者自己的密钥, 不能自动演示, 只在最后说明怎么试用"""
    say("还可以试用 Astra 里的 AI 编程助手 astracode (需要自己的模型服务密钥, 所以不在自动演示中):")
    emit("""    1. 编辑 src/user/sysroot/etc/astracode.conf, 以 DeepSeek 为例:
           BASE_URL=https://api.deepseek.com
           API_KEY=自己的密钥
           MODEL=deepseek-flash
    2. 在一个终端里运行 make proxy, 保持运行 (Astra 没有 TLS, 由它转成 HTTPS)
    3. 在另一个终端里运行 make run, 进入 Astra 后输入 astracode
    然后用中文或英文提要求, 例如: 写一个输出前 20 个素数的 C 程序, 编译并运行
    对话和 AI 读到的文件会发送给所配置的模型服务。截图见 docs/demo.md 第 11 节, 说明见 docs/extensions/19-astracode.md
""")


def main():
    global options
    p = argparse.ArgumentParser()
    p.add_argument("--scene", default="")
    p.add_argument("--rust", default="1")
    options = p.parse_args()
    try:
        chosen = [int(s) for s in options.scene.replace(",", " ").split()] or list(SCENES)
    except ValueError:
        chosen = [0]
    if set(chosen) - set(SCENES):
        sys.exit('SCENE 应为 1~9, 例如 make demo SCENE=4 或 make demo SCENE="1 3 7"\n' +
                 "\n".join(f"  {n}  {name}" for n, (name, _) in SCENES.items()))
    chosen = sorted(set(chosen))
    if options.rust != "1" and set(chosen) & {7, 8, 9}:
        print("RUST=0 的内核没有网络, 跳过场景 7~9")
        chosen = [n for n in chosen if n < 7]

    vm = None
    if set(chosen) - {6}:
        print("正在构建 Astra ...", flush=True)
        args = ["TARGET=target/demo", f"RUST={options.rust}"]
        make(f"-j{os.cpu_count()}", "build", *args)
        for port in [p for n, p in ((8, 8000), (9, 8001)) if n in chosen]:     # 只转发用得到的端口
            ports[port] = host_port(port)
            if ports[port] != port:
                print(f"端口 {port} 已被占用, 改用 {ports[port]}")
        rules = " ".join(f"hostfwd=tcp:127.0.0.1:{host}-:{guest}" for guest, host in ports.items())
        vm = Astra("run", *args, "HOST_RULES=" + rules, show=True)
    for n in chosen:
        title(n, SCENES[n][0])
        SCENES[n][1](vm)
    emit("\n")

    if failures:
        say(f"{checks} 项检查中有 {len(failures)} 项与预期不符: " + "; ".join(failures))
    else:
        say(f"演示完成, {checks} 项检查全部符合预期")
    if pages:
        say("Astra 仍在运行, 可以用浏览器 (Windows 或 Linux) 打开:" if sys.stdin.isatty() else "演示的网页:")
        for name, url in pages:
            emit(f"    {name}  {url}\n")
        if sys.stdin.isatty():
            input("\n看完后按回车退出 ... ")
    if vm:
        vm.kill()
    if chosen == list(SCENES):
        astracode_hint()
    os.makedirs(f"{ROOT}/target/demo", exist_ok=True)
    with open(f"{ROOT}/target/demo/transcript.txt", "w") as f:
        f.write(clean("".join(transcript)))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (KeyboardInterrupt, EOFError):
        print("\n演示已中断")
        sys.exit(130)
    finally:
        for left in list(running):
            left.kill()
