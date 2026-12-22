# 来源: 本项目原创。GPL v2。
# 自动化测试 (日志保存在test-logs/下, 详见docs/testing.md); 它们会反复make clean, 运行时不要同时在这个目录里构建
#   make test [RUST=0] [FSLOG=0] [TESTS="9 15"]   回归: 依次运行src/user/test下全部的test_N
#   make labtest                                 lab7/lab8的测试(TEST=1~7)与scripts/expected下的标准输出比对
#   make crashtest [ALL=1]                       断电实验 (默认每隔5次写盘取一个断电点, ALL=1时取全部)
#   make jobtest                                 作业控制的按键测试 (Ctrl-Z、jobs、fg、bg, 拓展十一)
#   make panictest                               内核panic: 停下所有核、打印调用栈
#   make nettest                                 宿主机与Astra之间的TCP: wget、httpd (需要python3与curl)
#   make codetest                                浏览器编辑器code的服务端与网页终端 (同上)
#   make agenttest                               对话式编程助手astracode, 使用假的模型服务 (需要python3)
.PHONY: test labtest crashtest jobtest panictest nettest codetest agenttest
test:
	scripts/regress.sh $(if $(filter command line,$(origin RUST)),RUST=$(RUST)) $(if $(filter command line,$(origin FSLOG)),FSLOG=$(FSLOG))
labtest:
	scripts/labtest.sh
crashtest:
	STEP=$(if $(filter 1,$(ALL)),1,5) scripts/crashtest.sh 1 test-logs/crashtest
jobtest:
	scripts/jobctl.sh test-logs/jobctl.log
panictest:
	scripts/panictest.sh test-logs/panic
nettest:
	scripts/nettest.sh
codetest:
	scripts/codetest.sh
agenttest:
	scripts/agenttest.sh

# astracode的宿主机代理 (HTTP -> HTTPS): Astra还没有TLS时的临时策略, 在另一个终端里运行, Ctrl-C退出
.PHONY: proxy
proxy:
	@python3 -I tools/astracode_proxy.py

# 演示: 自动输入命令, 依次展示各项功能 (docs/demo.md); 使用单独的 target/demo*, 不影响 make run 的磁盘
#   make demo [SCENE=4] [SCENE="1 3 7"]
.PHONY: demo
demo:
	@python3 -I scripts/demo.py --scene "$(SCENE)" --rust "$(RUST)"
