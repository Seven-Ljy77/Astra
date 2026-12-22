/*
 * 来源: 本项目原创，拓展十八（网页终端）。GPL v2。没有使用现成的终端组件。
 * 参考: 转义序列依据 ECMA-48 与 xterm 的控制序列说明。
 *
 * 网页终端: 解释 sh、vim、python 等发来的转义序列, 画在网页上, 并把按键发回去。
 * 与服务端的约定见 src/user/lib/wsterm.c: 二进制消息是键盘输入和终端输出, 文本消息"行 列"是窗口大小。
 *
 * 屏幕是"行"的数组, 行是"格子"的数组; 汉字等宽字符占两格, 第二格是空字符串。
 * 每一行对应网页上的一个div, 只重画改过的行; 滚出屏幕顶部的行留在上面, 就是滚动历史。
 * 选择和复制是浏览器原有的。
 */
"use strict";

const Term = (() => {
	const HISTORY = 2000;
	const WIDE = /[ᄀ-ᅟ⺀-〾ぁ-㏿㐀-䶿一-鿿ꀀ-꓏가-힣豈-﫿︰-﹏＀-｠￠-￦\u{1f300}-\u{1f64f}\u{1f900}-\u{1f9ff}\u{20000}-\u{3fffd}]/u;
	const ZERO = /[\p{Mn}\p{Me}​-‏︀-️]/u;
	const width = ch => ZERO.test(ch) ? 0 : WIDE.test(ch) ? 2 : 1;
	const BOLD = 1, INVERSE = 2;
	const PLAIN = {flags: 0, fg: 0, bg: 0}; /* fg, bg: 0是默认, 1~16是颜色 */
	const blank = (style = PLAIN) => ({ch: " ", style});
	const KEYS = {
		Enter: "\r", Backspace: "\x7f", Tab: "\t", Escape: "\x1b",
		ArrowUp: "\x1b[A", ArrowDown: "\x1b[B", ArrowRight: "\x1b[C", ArrowLeft: "\x1b[D",
		Home: "\x1b[H", End: "\x1b[F", Insert: "\x1b[2~", Delete: "\x1b[3~", PageUp: "\x1b[5~", PageDown: "\x1b[6~",
	};

	class Screen {
		constructor(box, send) {
			this.send = send;
			this.rows = 24, this.cols = 80;
			this.box = box;
			this.history = document.createElement("div");
			this.view = document.createElement("div");
			this.cursorBox = document.createElement("div");
			this.cursorBox.className = "cursor";
			this.input = document.createElement("textarea");
			this.input.className = "keys";
			this.input.setAttribute("aria-label", "终端输入");
			this.input.spellcheck = false;
			this.input.autocapitalize = "off";
			box.append(this.history, this.view, this.cursorBox, this.input);
			this.decoder = new TextDecoder();
			this.reset();
			this.listen();
		}

		reset() {
			this.lines = Array.from({length: this.rows}, () => this.newLine());
			this.main = null; /* 在备用屏幕上时, 保存着主屏幕 */
			this.x = this.y = 0;
			this.saved = {x: 0, y: 0, style: PLAIN};
			this.style = PLAIN;
			this.top = 0, this.bottom = this.rows - 1;
			this.wrap = false; /* 光标停在最后一列之后, 下一个字符换行 */
			this.showCursor = true;
			this.state = 0, this.params = "";
			this.history.replaceChildren();
			this.view.replaceChildren();
			this.lines.forEach(l => this.view.append(l.div));
			this.schedule();
		}

		newLine(style = PLAIN) {
			const cells = [];
			for (let i = 0; i < this.cols; i++) cells.push(blank(style));
			return {cells, div: document.createElement("div"), dirty: true};
		}

		/* ---- 解释输出 ---- */

		write(bytes) {
			const follow = this.atBottom();
			for (const ch of this.decoder.decode(bytes, {stream: true})) this.feed(ch);
			this.schedule(follow);
		}

		feed(ch) {
			const c = ch.codePointAt(0);
			if (c === 0x1b) { this.state = this.state === 3 ? 4 : 1; return; }
			if (this.state === 3) { if (c === 7) this.state = 0; return; } /* OSC (窗口标题等): 忽略 */
			if (this.state === 4) { this.state = ch === "\\" ? 0 : 3; return; }
			if (c < 32 || c === 127) return this.control(c);
			if (this.state === 0) return this.print(ch);
			if (this.state === 1) return this.escape(ch);
			if (this.state === 5) { this.state = 0; return; } /* ESC ( B 一类的字符集选择: 忽略 */
			if (c >= 0x40 && c <= 0x7e) { this.state = 0; this.csi(ch); } else if (this.params.length < 64) this.params += ch;
		}

		control(c) {
			if (c === 8) { this.x = Math.max(0, Math.min(this.x, this.cols - 1) - 1); this.wrap = false; }
			else if (c === 9) this.x = Math.min(this.cols - 1, (Math.floor(this.x / 8) + 1) * 8);
			else if (c >= 10 && c <= 12) { this.x = 0; this.down(); } /* 和经串口看到的一样: 换行回到行首 */
			else if (c === 13) { this.x = 0; this.wrap = false; }
		}

		escape(ch) {
			this.state = 0;
			if (ch === "[") { this.state = 2; this.params = ""; }
			else if (ch === "]") this.state = 3;
			else if ("()*+".includes(ch)) this.state = 5;
			else if (ch === "7") this.saved = {x: this.x, y: this.y, style: this.style};
			else if (ch === "8") this.restore();
			else if (ch === "D") this.down();
			else if (ch === "E") { this.x = 0; this.down(); }
			else if (ch === "M") { if (this.y === this.top) this.shift(this.top, this.bottom, -1); else this.move(this.x, this.y - 1); }
			else if (ch === "c") { this.reset(); }
		}

		csi(final) {
			const priv = /^[?>=]/.test(this.params) ? this.params[0] : "";
			const p = this.params.slice(priv.length).split(";").map(v => parseInt(v, 10) || 0);
			const n = Math.min(Math.max(p[0], 1), 1000);
			if (priv === "?") {
				if (final === "h" || final === "l") p.forEach(mode => this.mode(mode, final === "h"));
				return;
			}
			if (priv) return;
			const cells = () => this.lines[this.y];
			switch (final) {
			case "A": this.move(this.x, this.y - n); break;
			case "B": case "e": this.move(this.x, this.y + n); break;
			case "C": case "a": this.move(this.x + n, this.y); break;
			case "D": this.move(Math.min(this.x, this.cols - 1) - n, this.y); break;
			case "E": this.move(0, this.y + n); break;
			case "F": this.move(0, this.y - n); break;
			case "G": case "`": this.move(n - 1, this.y); break;
			case "d": this.move(this.x, n - 1); break;
			case "H": case "f": this.move(Math.max(p[1] || 1, 1) - 1, n - 1); break;
			case "J":
				if (p[0] === 0) { this.erase(this.y, this.x, this.cols); for (let y = this.y + 1; y < this.rows; y++) this.erase(y, 0, this.cols); }
				else if (p[0] === 1) { for (let y = 0; y < this.y; y++) this.erase(y, 0, this.cols); this.erase(this.y, 0, this.x + 1); }
				else if (p[0] === 2) for (let y = 0; y < this.rows; y++) this.erase(y, 0, this.cols);
				else if (p[0] === 3) this.history.replaceChildren();
				break;
			case "K": this.erase(this.y, p[0] === 0 ? this.x : 0, p[0] === 1 ? this.x + 1 : this.cols); break;
			case "X": this.erase(this.y, this.x, this.x + n); break;
			case "P": case "@": {
				const line = cells(), at = Math.min(this.x, this.cols - 1), m = Math.min(n, this.cols - at);
				if (final === "P") { line.cells.splice(at, m); for (let i = 0; i < m; i++) line.cells.push(blank(this.style)); }
				else { line.cells.splice(at, 0, ...Array.from({length: m}, () => blank(this.style))); line.cells.length = this.cols; }
				line.dirty = true;
				break;
			}
			case "L": if (this.y >= this.top && this.y <= this.bottom) this.shift(this.y, this.bottom, -n); break;
			case "M": if (this.y >= this.top && this.y <= this.bottom) this.shift(this.y, this.bottom, n, false); break;
			case "S": this.shift(this.top, this.bottom, n); break;
			case "T": this.shift(this.top, this.bottom, -n); break;
			case "m": this.sgr(p); break;
			case "r": {
				const top = Math.max(p[0], 1) - 1, bottom = Math.min(p[1] || this.rows, this.rows) - 1;
				if (top < bottom) { this.top = top; this.bottom = bottom; this.move(0, 0); }
				break;
			}
			case "s": this.saved = {x: this.x, y: this.y, style: this.style}; break;
			case "u": this.restore(); break;
			case "n": if (p[0] === 6) this.send(`\x1b[${this.y + 1};${Math.min(this.x, this.cols - 1) + 1}R`); break;
			}
		}

		mode(mode, on) {
			if (mode === 25) this.showCursor = on;
			else if (mode === 47 || mode === 1047 || mode === 1049) {
				if (on === !!this.main) return;
				if (on) {
					if (mode === 1049) this.saved = {x: this.x, y: this.y, style: this.style};
					this.main = this.lines;
					this.lines = Array.from({length: this.rows}, () => this.newLine());
				} else {
					this.lines = this.main;
					this.main = null;
					if (mode === 1049) this.restore();
				}
				this.history.hidden = on;
				this.view.replaceChildren(...this.lines.map(l => (l.dirty = true, l.div)));
				this.top = 0, this.bottom = this.rows - 1;
			}
		}

		sgr(p) {
			let {flags, fg, bg} = this.style;
			for (const v of p) {
				if (v === 0) flags = fg = bg = 0;
				else if (v === 1) flags |= BOLD;
				else if (v === 7) flags |= INVERSE;
				else if (v === 22) flags &= ~BOLD;
				else if (v === 27) flags &= ~INVERSE;
				else if (v >= 30 && v <= 37) fg = v - 29;
				else if (v === 39) fg = 0;
				else if (v >= 40 && v <= 47) bg = v - 39;
				else if (v === 49) bg = 0;
				else if (v >= 90 && v <= 97) fg = v - 81;
				else if (v >= 100 && v <= 107) bg = v - 91;
			}
			this.style = {flags, fg, bg};
		}

		print(ch) {
			const w = width(ch);
			if (w === 0) { /* 组合字符接在前一个格子上 */
				let at = this.wrap ? this.cols - 1 : this.x - 1;
				const cells = this.lines[this.y].cells;
				if (at > 0 && cells[at].ch === "") at--;
				if (at >= 0 && cells[at].ch.length < 8) { cells[at] = {ch: cells[at].ch + ch, style: cells[at].style}; this.lines[this.y].dirty = true; }
				return;
			}
			if (this.wrap || this.x + w > this.cols) {
				this.x = 0;
				this.down();
			}
			const line = this.lines[this.y];
			this.split(line, this.x);
			this.split(line, this.x + w);
			line.cells[this.x] = {ch, style: this.style};
			if (w === 2) line.cells[this.x + 1] = {ch: "", style: this.style};
			line.dirty = true;
			this.x += w;
			if (this.x >= this.cols) { this.x = this.cols - 1; this.wrap = true; }
		}

		/* 从第x列切开时, 跨在上面的宽字符换成空格 */
		split(line, x) {
			if (x > 0 && x < line.cells.length && line.cells[x].ch === "") {
				line.cells[x - 1] = blank(line.cells[x - 1].style);
				line.cells[x] = blank(line.cells[x].style);
			}
		}

		move(x, y) {
			this.x = Math.max(0, Math.min(x, this.cols - 1));
			this.y = Math.max(0, Math.min(y, this.rows - 1));
			this.wrap = false;
		}

		restore() {
			this.style = this.saved.style;
			this.move(this.saved.x, this.saved.y);
		}

		down() {
			this.wrap = false;
			if (this.y === this.bottom) this.shift(this.top, this.bottom, 1);
			else if (this.y < this.rows - 1) this.y++;
		}

		/* 第top到bottom行上移n行 (n为负时下移); 从主屏幕顶部滚出去的行进入历史 */
		shift(top, bottom, n, keep = true) {
			const m = Math.min(Math.abs(n), bottom - top + 1);
			const fresh = Array.from({length: m}, () => this.newLine(this.style.bg ? this.style : PLAIN));
			const out = n > 0 ? this.lines.splice(top, m) : this.lines.splice(bottom - m + 1, m);
			this.lines.splice(n > 0 ? bottom - m + 1 : top, 0, ...fresh);
			for (const line of out) {
				if (n > 0 && keep && top === 0 && !this.main) {
					this.render(line);
					this.history.append(line.div);
					while (this.history.childElementCount > HISTORY) this.history.firstChild.remove();
				} else line.div.remove();
			}
			const at = n > 0 ? bottom - m + 1 : top; /* 新行在屏幕里的位置 */
			this.view.insertBefore(fragment(fresh), this.lines[at + m]?.div ?? null);
			this.wrap = false;
		}

		erase(y, from, to) {
			const line = this.lines[y];
			from = Math.min(from, this.cols - 1), to = Math.min(to, this.cols);
			this.split(line, from);
			this.split(line, to);
			for (let x = from; x < to; x++) line.cells[x] = blank(this.style.bg ? this.style : PLAIN);
			line.dirty = true;
			this.wrap = false;
		}

		/* ---- 改变大小 ---- */

		resize(rows, cols) {
			if (rows === this.rows && cols === this.cols) return false;
			const fit = lines => {
				for (const line of lines) {
					while (line.cells.length < cols) line.cells.push(blank());
					if (line.cells.length > cols) {
						this.split(line, cols);
						line.cells.length = cols;
					}
					line.dirty = true;
				}
			};
			this.cols = cols;
			fit(this.lines);
			if (this.main) fit(this.main);
			/* 变矮: 先去掉光标下面的行, 再把上面的行移进历史 (备用屏幕的不保留); 变高: 在下面补空行 */
			const shrink = (lines, y, keep) => {
				while (lines.length > rows) {
					if (lines.length - 1 > y) lines.pop().div.remove();
					else {
						const line = lines.shift();
						if (keep) { this.render(line); this.history.append(line.div); } else line.div.remove();
						y--;
					}
				}
				while (lines.length < rows) lines.push(this.newLine());
				return y;
			};
			if (this.main) {
				this.saved = {...this.saved, y: Math.max(0, shrink(this.main, this.saved.y, true))};
				this.y = shrink(this.lines, this.y, false);
			} else this.y = shrink(this.lines, this.y, true);
			this.rows = rows;
			this.view.replaceChildren(...this.lines.map(l => l.div));
			this.top = 0, this.bottom = rows - 1;
			this.move(this.x, this.y);
			this.schedule(true);
			return true;
		}

		/* ---- 画到网页上 ---- */

		render(line) {
			if (!line.dirty) return;
			line.dirty = false;
			const parts = [];
			let text = "", style = PLAIN, end = line.cells.length;
			while (end > 0 && line.cells[end - 1].ch === " " && line.cells[end - 1].style === PLAIN) end--; /* 复制时不带行尾空格 */
			const flush = () => {
				if (!text) return;
				const {flags, fg, bg} = style;
				if (!flags && !fg && !bg) parts.push(text);
				else {
					const span = document.createElement("span");
					span.textContent = text;
					span.className = [flags & BOLD && "b", flags & INVERSE && "inv", fg && "f" + fg, bg && "g" + bg].filter(Boolean).join(" ");
					parts.push(span);
				}
				text = "";
			};
			for (let x = 0; x < end; x++) {
				const cell = line.cells[x];
				if (cell.ch === "") continue;
				if (cell.style !== style) flush(), style = cell.style;
				if (x + 1 < line.cells.length && line.cells[x + 1].ch === "") { /* 宽字符: 固定占两列, 与字体无关 */
					flush();
					const span = document.createElement("span");
					span.textContent = cell.ch;
					span.className = "w" + (style.flags & INVERSE ? " inv" : "") + (style.fg ? " f" + style.fg : "") + (style.bg ? " g" + style.bg : "");
					parts.push(span);
				} else text += cell.ch;
			}
			flush();
			line.div.replaceChildren(...parts);
		}

		atBottom() {
			return this.box.scrollHeight - this.box.scrollTop - this.box.clientHeight < 8;
		}

		schedule(follow) {
			this.follow ||= follow;
			if (this.pending) return;
			this.pending = true;
			queueMicrotask(() => {
				this.pending = false;
				this.lines.forEach(l => this.render(l));
				const line = this.lines[this.y], c = this.cursorBox;
				c.hidden = !this.showCursor;
				c.style.left = `calc(var(--pad) + ${this.x}ch)`;
				c.style.top = line.div.offsetTop + "px";
				c.textContent = line.cells[this.x].ch || " ";
				this.input.style.left = c.style.left; /* 输入法的候选框跟着光标 */
				this.input.style.top = c.style.top;
				if (this.follow) this.box.scrollTop = this.box.scrollHeight;
				this.follow = false;
			});
		}

		/* ---- 键盘、剪贴板 ---- */

		type(text) {
			this.send(text);
			this.box.scrollTop = this.box.scrollHeight;
		}

		listen() {
			const input = this.input;
			input.addEventListener("keydown", e => {
				e.stopPropagation(); /* 不触发编辑器的快捷键 */
				if (e.isComposing || e.keyCode === 229 || e.metaKey) return;
				const selected = String(getSelection()).length > 0;
				if (e.ctrlKey && e.key.toLowerCase() === "c" && (e.shiftKey || selected)) {
					e.preventDefault();
					if (selected) navigator.clipboard.writeText(String(getSelection())).catch(() => {});
					getSelection().removeAllRanges();
					return;
				}
				if (e.ctrlKey && e.key.toLowerCase() === "v") return; /* 浏览器的粘贴 */
				if (e.shiftKey && (e.key === "PageUp" || e.key === "PageDown")) {
					e.preventDefault();
					this.box.scrollTop += (e.key === "PageUp" ? -1 : 1) * this.box.clientHeight * 0.8;
					return;
				}
				let s = KEYS[e.key];
				if (e.ctrlKey && !e.altKey) {
					const k = e.key.length === 1 ? e.key.toUpperCase().charCodeAt(0) : 0;
					if (k >= 64 && k <= 95) s = String.fromCharCode(k - 64);
					else if (e.key === " ") s = "\0";
				} else if (e.altKey && !e.ctrlKey && e.key.length === 1) s = "\x1b" + e.key;
				if (e.key === "Tab" && e.shiftKey) s = "\x1b[Z";
				if (s === undefined) return;
				e.preventDefault();
				this.type(s);
			});
			const commit = () => {
				if (input.value) this.type(input.value.replace(/\r?\n/g, "\r"));
				input.value = "";
			};
			input.addEventListener("input", e => { if (!e.isComposing) commit(); });
			input.addEventListener("compositionend", commit);
			input.addEventListener("paste", e => {
				e.preventDefault();
				const text = e.clipboardData.getData("text/plain").replace(/\r?\n/g, "\r");
				if (text) this.type(text);
			});
			/* 点一下就能输入; 拖动选中文字时不抢走选区 */
			this.box.addEventListener("mouseup", e => { if (e.button === 0 && !String(getSelection())) this.focus(); });
			this.box.addEventListener("contextmenu", () => { input.focus({preventScroll: true}); });
		}

		focus() {
			this.input.focus({preventScroll: true});
		}
	}

	function fragment(lines) {
		const f = document.createDocumentFragment();
		for (const l of lines) f.append(l.div);
		return f;
	}

	return Screen;
})();
