#!/usr/bin/env python3
"""
Nexus Complete Automated E2E Interaction Test Suite (Desktop GL + Web WebGL2).

Exercises EVERY single interaction across:
  1. Native GPU Desktop (`nexus-desktop-gl` with `NEXUS_HIDDEN=1 NEXUS_DRIVE_STDIN=1`)
     + Always-On Desktop MCP Server (`127.0.0.1:<port>`)
  2. Web (`docs/site/nexus/` WebGL2 in Headless Chromium 1440x900 via pure-stdlib CDP)

Zero external pip dependencies (Python 3 stdlib + optional Pillow for PPM->PNG).
"""

import argparse
import base64
import hashlib
import http.server
import json
import math
import os
import shutil
import socket
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

try:
    from PIL import Image
    HAS_PIL = True
except Exception:
    HAS_PIL = False

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", ".."))
WEB_SITE_DIR = os.path.join(REPO_ROOT, "docs", "site", "nexus")
DEFAULT_DESKTOP_BIN = "/tmp/nexus-desktop-gl/nexus-desktop-gl"

# Input bitmasks matching `native_gl_api.glorious` & `nexus.js`
KEY_W = 1
KEY_S = 2
KEY_A = 4
KEY_D = 8
KEY_JUMP = 16
KEY_SPRINT = 32
KEY_CROUCH = 64
KEY_ROT_LEFT = 8192


# =============================================================================
# Minimal Pure-Stdlib WebSocket Client for Chrome DevTools Protocol (CDP)
# =============================================================================

class CdpWebSocket:
    def __init__(self, ws_url: str, timeout: float = 30.0):
        assert ws_url.startswith("ws://"), f"Unsupported ws url: {ws_url}"
        rest = ws_url[5:]
        host_port, path = rest.split("/", 1)
        path = "/" + path
        if ":" in host_port:
            host, port_s = host_port.split(":", 1)
            port = int(port_s)
        else:
            host, port = host_port, 80
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("CDP handshake closed")
            buf += chunk
        hdr, extra = buf.split(b"\r\n\r\n", 1)
        if b"101" not in hdr.split(b"\r\n", 1)[0]:
            raise RuntimeError(f"CDP handshake failed: {hdr!r}")
        self._buf = bytearray(extra)
        self._next_id = 1
        self.events = []

    def _read_exact(self, n: int) -> bytes:
        while len(self._buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("CDP socket EOF")
            self._buf.extend(chunk)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def send_text(self, text: str):
        payload = text.encode("utf-8")
        mask = os.urandom(4)
        header = bytearray([0x81])
        n = len(payload)
        if n < 126:
            header.append(0x80 | n)
        elif n < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", n))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", n))
        header.extend(mask)
        masked = bytes(payload[i] ^ mask[i & 3] for i in range(n))
        self.sock.sendall(bytes(header) + masked)

    def recv_frame(self) -> str:
        msg_chunks = []
        while True:
            b0, b1 = self._read_exact(2)
            fin = (b0 & 0x80) != 0
            opcode = b0 & 0x0F
            masked = (b1 & 0x80) != 0
            length = b1 & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._read_exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read_exact(8))[0]
            mask = self._read_exact(4) if masked else None
            data = self._read_exact(length)
            if mask:
                data = bytes(data[i] ^ mask[i & 3] for i in range(len(data)))
            if opcode == 0x8:
                raise RuntimeError("CDP WebSocket closed")
            if opcode == 0x9:
                # Ping -> Pong
                pong_mask = os.urandom(4)
                hdr = bytes([0x8A, 0x80 | len(data)]) + pong_mask
                self.sock.sendall(hdr + bytes(data[i] ^ pong_mask[i & 3] for i in range(len(data))))
                continue
            if opcode == 0xA:
                continue
            msg_chunks.append(data)
            if fin:
                return b"".join(msg_chunks).decode("utf-8", errors="replace")

    def call(self, method: str, params=None) -> dict:
        cid = self._next_id
        self._next_id += 1
        req = {"id": cid, "method": method}
        if params is not None:
            req["params"] = params
        self.send_text(json.dumps(req))
        while True:
            raw = self.recv_frame()
            obj = json.loads(raw)
            if "id" in obj and obj["id"] == cid:
                if "error" in obj:
                    raise RuntimeError(f"CDP {method} error: {obj['error']}")
                return obj.get("result", {})
            self.events.append(obj)

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


# =============================================================================
# Desktop GL Driver (`nexus-desktop-gl` over `NEXUS_DRIVE_STDIN=1`)
# =============================================================================

class DesktopDriver:
    platform = "desktop"

    def __init__(self, binary: str, shot_dir: str):
        self.binary = binary
        self.shot_dir = shot_dir
        os.makedirs(shot_dir, exist_ok=True)
        env = os.environ.copy()
        env["NEXUS_HIDDEN"] = "1"
        env["NEXUS_DRIVE_STDIN"] = "1"
        env["NEXUS_DRIVE_DIR"] = shot_dir
        env["NEXUS_WIDTH"] = "1440"
        env["NEXUS_HEIGHT"] = "900"
        env["SDL_AUDIODRIVER"] = "dummy"
        self.proc = subprocess.Popen(
            [binary],
            cwd=REPO_ROOT,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self.mcp_port = 0
        self.gl_errors = []
        self.stderr_lines = []
        self._stderr_thread = threading.Thread(target=self._drain_stderr, daemon=True)
        self._stderr_thread.start()
        deadline = time.time() + 25.0
        while time.time() < deadline:
            line = self.proc.stdout.readline()
            if not line:
                rc = self.proc.poll()
                raise RuntimeError(f"Desktop binary exited early (rc={rc}): {''.join(self.stderr_lines)}")
            line = line.strip()
            if line.startswith("READY"):
                for tok in line.split():
                    if tok.startswith("mcp_port="):
                        self.mcp_port = int(tok.split("=", 1)[1])
                break
        else:
            raise RuntimeError("Timed out waiting for Desktop GL READY")

    def _drain_stderr(self):
        for ln in self.proc.stderr:
            self.stderr_lines.append(ln)

    def _cmd(self, cmd: str, expect_prefix: str = "OK") -> str:
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()
        while True:
            ln = self.proc.stdout.readline()
            if not ln:
                raise RuntimeError(f"Desktop process died on `{cmd}`: {''.join(self.stderr_lines)}")
            s = ln.strip()
            if s.startswith(expect_prefix) or s.startswith("ERR"):
                if s.startswith("ERR"):
                    raise RuntimeError(f"Desktop command `{cmd}` returned {s}")
                return s

    def step(self, frames: int = 3, keys: int = 0, dx: float = 0.0, dy: float = 0.0):
        self._cmd(f"STEP {frames} {keys} {dx:.3f} {dy:.3f}")

    def state(self) -> dict:
        s = self._cmd("STATE", "STATE ")
        obj = json.loads(s[6:])
        if obj.get("gl_error", 0) != 0:
            self.gl_errors.append(obj["gl_error"])
        app = obj["app"]
        app["pointerLocked"] = bool(obj.get("pointer_locked", 0))
        app["mcpPort"] = int(obj.get("mcp_port", 0))
        app["glError"] = int(obj.get("gl_error", 0))
        return app

    def key(self, name: str, ctrl: bool = False):
        self._cmd(f"KEY {name} {1 if ctrl else 0}")

    def type_text(self, txt: str):
        # Simulate real keyboard: send KEYDOWN for hotkey letters so we verify
        # hotkey letters inside text NEVER toggle panels, then SDL_TEXTINPUT!
        hotkey_map = {
            "k": "k", "K": "k", "i": "i", "I": "i", "m": "m", "M": "m",
            "a": "a", "A": "a", "c": "c", "C": "c", "~": "grave", "`": "grave",
        }
        for ch in txt:
            if ch in hotkey_map:
                self.key(hotkey_map[ch], False)
            self._cmd(f"TEXT {ch}")

    def set_clipboard(self, txt: str):
        esc = txt.replace("\\", "\\\\").replace("\r", "").replace("\n", "\\n")
        self._cmd(f"CLIPBOARD_SET {esc}")

    def get_clipboard(self) -> str:
        s = self._cmd("CLIPBOARD_GET", "CLIP ")
        return s[5:].replace("\\n", "\n")

    def paste(self, txt: str):
        self.set_clipboard(txt)
        self.key("v", ctrl=True)

    def mouse_move(self, nx: float, ny: float, dx: int = 0, dy: int = 0):
        self._cmd(f"MOUSE_MOVE {nx:.5f} {ny:.5f} {dx} {dy}")

    def mouse_down(self, btn: int, nx: float, ny: float):
        self._cmd(f"MOUSE_DOWN {btn} {nx:.5f} {ny:.5f}")

    def mouse_up(self, btn: int, nx: float, ny: float):
        self._cmd(f"MOUSE_UP {btn} {nx:.5f} {ny:.5f}")

    def click(self, nx: float, ny: float, btn: int = 0):
        self._cmd(f"CLICK {btn} {nx:.5f} {ny:.5f}")

    def drag(self, nx1: float, ny1: float, nx2: float, ny2: float, steps: int = 10, btn: int = 0):
        self.mouse_down(btn, nx1, ny1)
        self.step(1)
        prev_nx, prev_ny = nx1, ny1
        for i in range(1, steps + 1):
            t = i / float(steps)
            cur_nx = nx1 + (nx2 - nx1) * t
            cur_ny = ny1 + (ny2 - ny1) * t
            dx = int(round((cur_nx - prev_nx) * 1440.0))
            dy = int(round((cur_ny - prev_ny) * 900.0))
            self.mouse_move(cur_nx, cur_ny, dx=dx, dy=dy)
            prev_nx, prev_ny = cur_nx, cur_ny
            self.step(1)
        self.mouse_up(btn, nx2, ny2)
        self.step(2)

    def wheel(self, wy: int):
        self._cmd(f"WHEEL {wy}")

    def focus_lost(self):
        self._cmd("FOCUS_LOST")

    def shot(self, name: str) -> str:
        self._cmd(f"SHOT {name}")
        ppm = os.path.join(self.shot_dir, f"{name}.ppm")
        png = os.path.join(self.shot_dir, f"{name}.png")
        if HAS_PIL and os.path.exists(ppm):
            Image.open(ppm).save(png)
            os.remove(ppm)
            return png
        return ppm

    def close(self):
        try:
            self._cmd("QUIT")
        except Exception:
            pass
        try:
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()
        for pipe in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            try:
                if pipe is not None:
                    pipe.close()
            except Exception:
                pass


# =============================================================================
# Web WebGL2 Driver (Local HTTP + Headless Chromium 1440x900 via CDP)
# =============================================================================

class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass


class WebDriver:
    platform = "web"

    def __init__(self, shot_dir: str):
        self.shot_dir = shot_dir
        os.makedirs(shot_dir, exist_ok=True)
        self.width = 1440
        self.height = 900
        self.console_errors = []
        self.page_errors = []
        self.http_errors = []
        self._clipboard = ""

        # Start local HTTP server serving `docs/site/nexus/`
        handler = lambda *a, **kw: QuietHandler(*a, directory=WEB_SITE_DIR, **kw)
        self.httpd = socketserver.TCPServer(("127.0.0.1", 0), handler)
        self.http_port = self.httpd.server_address[1]
        self._http_thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self._http_thread.start()

        # Pick free port for Chromium CDP
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        self.cdp_port = s.getsockname()[1]
        s.close()

        self.user_data_dir = tempfile.mkdtemp(prefix="nexus-e2e-chrome-")
        chromium_bin = shutil.which("chromium") or shutil.which("google-chrome")
        if not chromium_bin:
            raise RuntimeError("No chromium binary found in PATH")

        self.proc = subprocess.Popen(
            [
                chromium_bin,
                "--headless=new",
                f"--remote-debugging-port={self.cdp_port}",
                f"--user-data-dir={self.user_data_dir}",
                f"--window-size={self.width},{self.height}",
                "--no-sandbox",
                "--disable-gpu-sandbox",
                "--use-gl=angle",
                "--use-angle=gl",
                "--enable-webgl",
                "--ignore-gpu-blocklist",
                "--mute-audio",
                "about:blank",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        # Wait for CDP /json/list
        ws_url = None
        deadline = time.time() + 20.0
        while time.time() < deadline:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{self.cdp_port}/json/list", timeout=2) as resp:
                    targets = json.loads(resp.read().decode("utf-8"))
                    for t in targets:
                        if t.get("type") == "page" and "webSocketDebuggerUrl" in t:
                            ws_url = t["webSocketDebuggerUrl"]
                            break
                if ws_url:
                    break
            except Exception:
                time.sleep(0.15)
        if not ws_url:
            raise RuntimeError("Timed out waiting for Chromium CDP")

        self.cdp = CdpWebSocket(ws_url, timeout=30.0)
        self.cdp.call("Page.enable")
        self.cdp.call("Runtime.enable")
        self.cdp.call("Network.enable")
        self.cdp.call("Emulation.setDeviceMetricsOverride", {
            "width": self.width,
            "height": self.height,
            "deviceScaleFactor": 1,
            "mobile": False,
        })

        # Navigate to local Nexus web page with `?offline=1` (zero external network traffic)
        url = f"http://127.0.0.1:{self.http_port}/?offline=1"
        self.cdp.call("Page.navigate", {"url": url})

        # Wait until WASM engine initializes and exposes `window.__nexusState.e2eState`
        deadline = time.time() + 45.0
        while time.time() < deadline:
            ready = self.eval_js("Boolean(window.__nexusState && typeof window.__nexusState.e2eState === 'function' && window.__nexusState.frame >= 4)")
            if ready:
                break
            time.sleep(0.2)
        else:
            self._drain_events()
            raise RuntimeError(
                f"Timed out waiting for Web Nexus init. console={self.console_errors} page={self.page_errors}"
            )
        # Allow default avatar fetch to settle
        self.step(12)

    def _drain_events(self):
        for ev in self.cdp.events:
            m = ev.get("method", "")
            p = ev.get("params", {})
            if m == "Runtime.exceptionThrown":
                self.page_errors.append(json.dumps(p.get("exceptionDetails", {})))
            elif m == "Runtime.consoleAPICalled" and p.get("type") == "error":
                txt = " ".join(str(a.get("value", a.get("description", ""))) for a in p.get("args", []))
                self.console_errors.append(txt)
            elif m == "Network.responseReceived":
                resp = p.get("response", {})
                status = resp.get("status", 200)
                rurl = resp.get("url", "")
                if status >= 400 and "127.0.0.1" in rurl:
                    self.http_errors.append(f"{status} {rurl}")
        self.cdp.events.clear()

    def eval_js(self, expr: str):
        res = self.cdp.call("Runtime.evaluate", {
            "expression": expr,
            "returnByValue": True,
            "awaitPromise": True,
        })
        self._drain_events()
        if "exceptionDetails" in res:
            raise RuntimeError(f"JS eval error: {res['exceptionDetails']}")
        return res.get("result", {}).get("value")

    def step(self, frames: int = 4, keys: int = 0, dx: float = 0.0, dy: float = 0.0):
        # Hold keys via real DOM keydown/keyup if requested, or wait `frames` RAF ticks
        down_codes = []
        bit_to_code = [
            (KEY_W, "KeyW", "w"), (KEY_S, "KeyS", "s"),
            (KEY_A, "KeyA", "a"), (KEY_D, "KeyD", "d"),
            (KEY_JUMP, "Space", " "), (KEY_SPRINT, "ShiftLeft", "Shift"),
            (KEY_CROUCH, "KeyC", "c"), (KEY_ROT_LEFT, "KeyQ", "q"),
        ]
        for bit, code, key in bit_to_code:
            if keys & bit:
                down_codes.append((code, key))
                self.cdp.call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": code, "key": key})
        # Wait N animation frames
        self.eval_js(
            f"new Promise(r => {{ let k = {max(1, frames)}; "
            f"function f() {{ if (--k <= 0) r(true); else requestAnimationFrame(f); }} "
            f"requestAnimationFrame(f); }})"
        )
        for code, key in down_codes:
            self.cdp.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": code, "key": key})
        self._drain_events()

    def state(self) -> dict:
        app = self.eval_js("window.__nexusState.e2eState()")
        if not isinstance(app, dict):
            raise RuntimeError(f"Web e2eState returned {app!r}")
        app["pointerLocked"] = False
        app["glError"] = 0
        return app

    def _key_spec(self, name: str):
        special = {
            "escape": ("Escape", "Escape", 27),
            "tab": ("Tab", "Tab", 9),
            "grave": ("Backquote", "~", 192),
            "enter": ("Enter", "Enter", 13),
            "backspace": ("Backspace", "Backspace", 8),
            "delete": ("Delete", "Delete", 46),
            "home": ("Home", "Home", 36),
            "end": ("End", "End", 35),
            "up": ("ArrowUp", "ArrowUp", 38),
            "down": ("ArrowDown", "ArrowDown", 40),
            "left": ("ArrowLeft", "ArrowLeft", 37),
            "right": ("ArrowRight", "ArrowRight", 39),
            "space": ("Space", " ", 32),
            "lbracket": ("BracketLeft", "[", 219),
            "rbracket": ("BracketRight", "]", 221),
        }
        if name in special:
            return special[name]
        if len(name) == 1:
            c = name
            if "a" <= c.lower() <= "z":
                return (f"Key{c.upper()}", c, ord(c.upper()))
            if "0" <= c <= "9":
                return (f"Digit{c}", c, ord(c))
        raise ValueError(f"Unknown key name: {name}")

    def key(self, name: str, ctrl: bool = False):
        code, k, vk = self._key_spec(name)
        mods = 2 if ctrl else 0  # CDP modifier bit 2 = Ctrl
        self.cdp.call("Input.dispatchKeyEvent", {
            "type": "rawKeyDown",
            "code": code,
            "key": k,
            "windowsVirtualKeyCode": vk,
            "modifiers": mods,
        })
        self.cdp.call("Input.dispatchKeyEvent", {
            "type": "keyUp",
            "code": code,
            "key": k,
            "windowsVirtualKeyCode": vk,
            "modifiers": mods,
        })
        self._drain_events()

    def type_text(self, txt: str):
        for ch in txt:
            if "a" <= ch.lower() <= "z":
                code = f"Key{ch.upper()}"
                vk = ord(ch.upper())
            elif "0" <= ch <= "9":
                code = f"Digit{ch}"
                vk = ord(ch)
            elif ch == "~" or ch == "`":
                code = "Backquote"
                vk = 192
            elif ch == " ":
                code = "Space"
                vk = 32
            else:
                code = ""
                vk = ord(ch) if ord(ch) < 128 else 0
            self.cdp.call("Input.dispatchKeyEvent", {
                "type": "keyDown",
                "code": code,
                "key": ch,
                "text": ch,
                "windowsVirtualKeyCode": vk,
            })
            self.cdp.call("Input.dispatchKeyEvent", {
                "type": "keyUp",
                "code": code,
                "key": ch,
                "windowsVirtualKeyCode": vk,
            })
        self._drain_events()

    def paste(self, txt: str):
        # Dispatch real Ctrl+V keydown (verify it doesn't break or close graph) + synthetic paste event
        self.key("v", ctrl=True)
        self.eval_js(
            f"(() => {{ const e = new Event('paste', {{ cancelable: true }}); "
            f"e.clipboardData = {{ getData: () => {json.dumps(txt)} }}; "
            f"window.dispatchEvent(e); }})()"
        )

    def _xy(self, nx: float, ny: float):
        return (nx * self.width, ny * self.height)

    def mouse_move(self, nx: float, ny: float, dx: int = 0, dy: int = 0):
        x, y = self._xy(nx, ny)
        self.cdp.call("Input.dispatchMouseEvent", {"type": "mouseMoved", "x": x, "y": y})

    def mouse_down(self, btn: int, nx: float, ny: float):
        x, y = self._xy(nx, ny)
        bname = "right" if btn == 2 else "left"
        self.cdp.call("Input.dispatchMouseEvent", {
            "type": "mousePressed", "x": x, "y": y, "button": bname, "clickCount": 1
        })

    def mouse_up(self, btn: int, nx: float, ny: float):
        x, y = self._xy(nx, ny)
        bname = "right" if btn == 2 else "left"
        self.cdp.call("Input.dispatchMouseEvent", {
            "type": "mouseReleased", "x": x, "y": y, "button": bname, "clickCount": 1
        })

    def click(self, nx: float, ny: float, btn: int = 0):
        self.mouse_move(nx, ny)
        self.mouse_down(btn, nx, ny)
        self.mouse_up(btn, nx, ny)

    def drag(self, nx1: float, ny1: float, nx2: float, ny2: float, steps: int = 10, btn: int = 0):
        self.mouse_move(nx1, ny1)
        self.mouse_down(btn, nx1, ny1)
        self.step(1)
        for i in range(1, steps + 1):
            t = i / float(steps)
            self.mouse_move(nx1 + (nx2 - nx1) * t, ny1 + (ny2 - ny1) * t)
            self.step(1)
        self.mouse_up(btn, nx2, ny2)
        self.step(2)

    def wheel(self, wy: int):
        # Match SDL wheel sign: positive wy = scroll up (negative DOM deltaY)
        self.cdp.call("Input.dispatchMouseEvent", {
            "type": "mouseWheel",
            "x": self.width * 0.5,
            "y": self.height * 0.5,
            "deltaX": 0,
            "deltaY": -wy * 120,
        })

    def focus_lost(self):
        self.eval_js("window.dispatchEvent(new Event('blur'))")

    def shot(self, name: str) -> str:
        res = self.cdp.call("Page.captureScreenshot", {"format": "png"})
        out = os.path.join(self.shot_dir, f"{name}.png")
        with open(out, "wb") as fp:
            fp.write(base64.b64decode(res["data"]))
        return out

    def close(self):
        self._drain_events()
        try:
            self.cdp.close()
        except Exception:
            pass
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
            except Exception:
                pass
        try:
            self.httpd.shutdown()
            self.httpd.server_close()
        except Exception:
            pass
        shutil.rmtree(self.user_data_dir, ignore_errors=True)


# =============================================================================
# Assertion Harness & Helpers
# =============================================================================

class TestRunner:
    def __init__(self, label: str):
        self.label = label
        self.passed = 0
        self.failed = 0
        self.failures = []

    def check(self, cond: bool, name: str, detail: str = ""):
        if cond:
            self.passed += 1
            print(f"  [PASS] [{self.label}] {name}")
        else:
            self.failed += 1
            msg = f"[{self.label}] {name}" + (f" :: {detail}" if detail else "")
            self.failures.append(msg)
            print(f"  [FAIL] {msg}", file=sys.stderr)


def find_hit(st: dict, action: str, prefix: bool = False):
    for h in st.get("hits", []):
        a = h.get("a", "")
        if (prefix and a.startswith(action)) or (not prefix and a == action):
            nx, ny = h.get("nx", -1.0), h.get("ny", -1.0)
            if 0.02 <= nx <= 0.98 and 0.02 <= ny <= 0.98:
                return h
    return None


def vec_finite(v) -> bool:
    return isinstance(v, list) and len(v) == 3 and all(isinstance(x, (int, float)) and math.isfinite(x) for x in v)


def vec_dist(a, b) -> float:
    return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(3)))


# =============================================================================
# Build a minimal valid ABI-3 GBC1 bytecode module: `fn answer() -> i64 { 42 }`
# =============================================================================

def build_minimal_gbc1_answer42_hex() -> str:
    b = bytearray()
    b.extend(b"GBC1")
    b.extend(struct.pack("<H", 1))     # version = 1
    b.extend(struct.pack("<B", 0))     # has_main = 0
    b.extend(struct.pack("<I", 0))     # main_fn = 0
    b.extend(struct.pack("<I", 0))     # statics = 0
    b.extend(struct.pack("<I", 0))     # ext_names = 0
    b.extend(struct.pack("<I", 0))     # globals = 0
    b.extend(struct.pack("<I", 1))     # fns = 1
    # fn 0: answer() -> i64
    for s in (b"answer", b"answer"):
        b.extend(struct.pack("<I", len(s)))
        b.extend(s)
    b.extend(struct.pack("<B", 5))     # ret_ty = TY_I64
    b.extend(struct.pack("<I", 0))     # params = 0
    b.extend(struct.pack("<I", 1))     # val_tys = [TY_I64]
    b.extend(struct.pack("<B", 5))
    b.extend(struct.pack("<I", 0))     # slots = 0
    b.extend(struct.pack("<I", 0))     # frame_bufs = 0
    b.extend(struct.pack("<I", 0))     # args = 0
    b.extend(struct.pack("<I", 0))     # switch_cases = 0
    b.extend(struct.pack("<I", 1))     # insts = 1
    # inst 0: res=0, ty=5(I64), dead=0, op=2(ConstInt), imm=42
    b.extend(struct.pack("<IBBBQ", 0, 5, 0, 2, 42))
    b.extend(struct.pack("<I", 1))     # blocks = 1
    b.extend(struct.pack("<I", 0))     # block 0 params = 0
    b.extend(struct.pack("<I", 1))     # block 0 insts = [0]
    b.extend(struct.pack("<I", 0))
    b.extend(struct.pack("<BI", 1, 0)) # term = RetVal(0)
    return b.hex()


# =============================================================================
# Unified Complete Interaction Suite (Runs Identically on Desktop GL & Web!)
# =============================================================================

def run_unified_interactions(drv, t: TestRunner):
    is_desktop = drv.platform == "desktop"

    # -------------------------------------------------------------------------
    # 1. Locomotion, Camera & Cursor Capture
    # -------------------------------------------------------------------------
    st0 = drv.state()
    t.check(vec_finite(st0["charPos"]), "Initial charPos finite", str(st0["charPos"]))
    t.check(not st0["ui"]["dashOpen"] and not st0["ui"]["graphOpen"], "No UI open on spawn")

    if is_desktop:
        drv.click(0.5, 0.5, btn=0)
        drv.step(2)
        st = drv.state()
        t.check(st["pointerLocked"], "Desktop LMB captures cursor (pointer_locked==1)")

        yaw0, pitch0 = st["camYaw"], st["camPitch"]
        for _ in range(5):
            drv.mouse_move(0.5, 0.5, dx=24, dy=-4)
            drv.step(1)
        st = drv.state()
        t.check(abs(st["camYaw"] - yaw0) > 0.05, "Desktop mouse-look rotates camera yaw", f"{yaw0}->{st['camYaw']}")
        t.check(abs(st["camPitch"] - pitch0) > 0.01, "Desktop mouse-look tilts camera pitch", f"{pitch0}->{st['camPitch']}")
    else:
        yaw0 = st0["camYaw"]
        drv.drag(0.5, 0.5, 0.62, 0.45, steps=6, btn=2)
        st = drv.state()
        t.check(abs(st["camYaw"] - yaw0) > 0.05, "Web RMB-drag rotates camera yaw", f"{yaw0}->{st['camYaw']}")

    # WASD + Shift + Space + C + Q locomotion
    pos0 = drv.state()["charPos"]
    drv.step(18, keys=KEY_W | KEY_SPRINT)
    drv.step(8, keys=KEY_D | KEY_JUMP)
    drv.step(8, keys=KEY_A | KEY_CROUCH)
    drv.step(6, keys=KEY_S | KEY_ROT_LEFT)
    drv.step(10)
    pos1 = drv.state()["charPos"]
    t.check(vec_finite(pos1) and vec_dist(pos0, pos1) > 0.25, "WASD+Shift+Space+C+Q moves character", f"{pos0}->{pos1}")

    # Mouse Wheel zoom 3rd <-> 1st person
    for _ in range(18):
        drv.wheel(1)
        drv.step(1)
    drv.step(12)
    st_1p = drv.state()
    t.check(st_1p["firstPerson"] or st_1p["camTargetDist"] < 0.5, "Mouse wheel zooms into 1st person", f"1p={st_1p['firstPerson']} td={st_1p['camTargetDist']}")
    for _ in range(14):
        drv.wheel(-1)
        drv.step(1)
    drv.step(12)
    st_3p = drv.state()
    t.check((not st_3p["firstPerson"]) and st_3p["camTargetDist"] > 1.0, "Mouse wheel zooms back to 3rd person", f"1p={st_3p['firstPerson']} td={st_3p['camTargetDist']}")

    if is_desktop:
        drv.key("escape")
        drv.step(1)
        t.check(not drv.state()["pointerLocked"], "Desktop Esc releases cursor")
        drv.click(0.5, 0.5, btn=0)
        drv.step(1)
        t.check(drv.state()["pointerLocked"], "Desktop re-captures cursor")
        drv.focus_lost()
        drv.step(1)
        t.check(not drv.state()["pointerLocked"], "Desktop FOCUS_LOST releases cursor")

    # Sit/Stand toggle (F), Emotes (7/8/9/0), Avatar cycle ([ / ])
    drv.key("f")
    drv.step(2)
    t.check(drv.state()["emote"] == 3, "F toggles Sit (emote==3)", str(drv.state()["emote"]))
    drv.key("f")
    drv.step(2)
    t.check(drv.state()["emote"] == 0, "F again toggles Stand (emote==0)", str(drv.state()["emote"]))
    for k, expected in [("7", 1), ("8", 2), ("9", 3), ("0", 0)]:
        drv.key(k)
        drv.step(1)
        t.check(drv.state()["emote"] == expected, f"Emote key {k} sets emote=={expected}", str(drv.state()["emote"]))

    av0 = drv.state()["ui"]["activeAvatarKey"]
    drv.key("rbracket")
    drv.step(15)
    av1 = drv.state()["ui"]["activeAvatarKey"]
    drv.key("lbracket")
    drv.step(15)
    av2 = drv.state()["ui"]["activeAvatarKey"]
    t.check(av1 != av0 and av2 == av0, "Avatar cycle [ / ] swaps & returns", f"{av0}->{av1}->{av2}")

    # -------------------------------------------------------------------------
    # 2. Tools & World Sandbox Actions
    # -------------------------------------------------------------------------
    for k, tid in [("1", 0), ("2", 1), ("3", 2), ("4", 3), ("5", 4), ("b", 4), ("6", 5)]:
        drv.key(k)
        drv.step(1)
        t.check(drv.state()["tool"] == tid, f"Tool key '{k}' selects tool=={tid}", str(drv.state()["tool"]))

    # P Spawn Prop -> assert body & prop count increases
    pre_b = drv.state()["bodies"]
    pre_p = drv.state()["props"]
    drv.key("p")
    drv.step(3)
    st_p = drv.state()
    t.check(st_p["bodies"] > pre_b and st_p["props"] > pre_p, "P spawns physics prop", f"bodies {pre_b}->{st_p['bodies']} props {pre_p}->{st_p['props']}")

    # Primary tool use: 3D Brush (tool 4) stroke increases brushStrokes, plus Toolgun (tool 2)
    drv.key("5")
    drv.step(2)
    pre_strokes = drv.state()["brushStrokes"]
    if is_desktop:
        # Capture cursor first, then LMB press + mouse-look sweep + LMB up
        drv.click(0.5, 0.5, btn=0)
        drv.step(1)
        drv.mouse_down(0, 0.5, 0.5)
        drv.step(1)
        for _ in range(5):
            drv.mouse_move(0.5, 0.5, dx=25, dy=-8)
            drv.step(2)
        drv.mouse_up(0, 0.5, 0.5)
        drv.step(2)
        drv.key("escape")
        drv.step(1)
    else:
        drv.mouse_down(0, 0.5, 0.5)
        drv.step(2)
        for dx_n in (0.54, 0.58, 0.62, 0.66):
            drv.mouse_move(dx_n, 0.48)
            drv.step(2)
        drv.mouse_up(0, 0.66, 0.48)
        drv.step(2)
    t.check(drv.state()["brushStrokes"] > pre_strokes, "3D Brush LMB paints ribbon stroke", f"{pre_strokes}->{drv.state()['brushStrokes']}")

    # Toolgun (3) & Grab (1)
    drv.key("3")
    drv.step(1)
    pre_p2 = drv.state()["props"]
    if is_desktop:
        drv.click(0.5, 0.5, btn=0)  # capture
        drv.step(1)
        drv.click(0.5, 0.5, btn=0)  # fire toolgun
        drv.step(2)
        drv.key("escape")
        drv.step(1)
    else:
        drv.click(0.5, 0.5, btn=0)
        drv.step(2)
    t.check(drv.state()["props"] >= pre_p2, "Toolgun primary LMB executes cleanly")
    drv.key("1")
    drv.step(1)

    # Gizmo modes G / R / X
    for k, gm in [("g", 0), ("r", 1), ("x", 2)]:
        drv.key(k)
        drv.step(1)
        t.check(drv.state()["gizmo"] == gm, f"Gizmo key '{k}' sets mode=={gm}", str(drv.state()["gizmo"]))

    # E Interact, L Toggle Mirror, T Toggle Bot, V Cycle Debug
    drv.key("e")
    drv.step(2)
    m0 = drv.state()["mirror"]
    drv.key("l")
    drv.step(2)
    t.check(drv.state()["mirror"] != m0, "L toggles mirror")
    b0 = drv.state()["bot"]
    drv.key("t")
    drv.step(2)
    t.check(drv.state()["bot"] != b0, "T toggles bot")
    d0 = drv.state()["debugMode"]
    drv.key("v")
    drv.step(2)
    t.check(drv.state()["debugMode"] != d0, "V cycles debug mode")
    # Reset debug mode back to 0 so screenshots stay clean
    while drv.state()["debugMode"] != 0:
        drv.key("v")
        drv.step(1)

    # -------------------------------------------------------------------------
    # 3. 3D Curved Dash (Tab / M / I + Drag + ALL 6 Tabs + X / Esc Close)
    # -------------------------------------------------------------------------
    if is_desktop:
        drv.click(0.5, 0.5, btn=0)  # capture first so we verify Tab auto-releases!
        drv.step(1)
    drv.key("tab")
    drv.step(3)
    st_d = drv.state()
    t.check(st_d["ui"]["dashOpen"] and (not st_d["pointerLocked"]), "Tab opens 3D Dash & auto-releases cursor")

    # Drag Dash header bar cleanly!
    dh = find_hit(st_d, "drag_dash")
    t.check(dh is not None, "Dash drag header hit projected on screen")
    if dh:
        dp0 = st_d["ui"]["dashPos"]
        drv.drag(dh["nx"], dh["ny"], min(0.85, dh["nx"] + 0.14), max(0.10, dh["ny"] - 0.05), steps=8)
        st_dd = drv.state()
        dp1 = st_dd["ui"]["dashPos"]
        t.check(
            vec_finite(dp1) and not st_dd["ui"]["dragging"] and 0.03 < vec_dist(dp0, dp1) < 2.5,
            "Dragging Dash header moves panel smoothly without flying away or NaN",
            f"{dp0}->{dp1}"
        )
        drv.shot("dash_dragged")
        # Close & re-open via M so Dash is cleanly re-centered for tab tests
        drv.key("escape")
        drv.step(2)
        t.check(not drv.state()["ui"]["dashOpen"], "Esc closes Dash cleanly")

    drv.key("m")
    drv.step(3)
    t.check(drv.state()["ui"]["dashOpen"] and drv.state()["ui"]["dashTab"] == "worlds", "M opens Dash on Worlds tab")

    # Worlds tab: edit world title, create world, copy invite, fly_island
    h_wt = find_hit(drv.state(), "focus:world_title")
    t.check(h_wt is not None, "Worlds tab title input visible")
    if h_wt:
        drv.click(h_wt["nx"], h_wt["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["textFocused"] and drv.state()["ui"]["focusKind"] == "world_title", "Clicked world title focuses input")
        drv.key("a", ctrl=True)
        drv.step(1)
        drv.type_text("E2E Sky Citadel")
        drv.step(2)
        t.check(drv.state()["ui"]["worldTitle"] == "E2E Sky Citadel", "World title edited cleanly", drv.state()["ui"]["worldTitle"])
        drv.key("enter")
        drv.step(1)
    pre_mw = drv.state()["mountedWorlds"]
    h_cw = find_hit(drv.state(), "create_world")
    if h_cw:
        drv.click(h_cw["nx"], h_cw["ny"])
        drv.step(3)
        t.check(drv.state()["mountedWorlds"] >= pre_mw, "Create World executes cleanly")
    h_inv = find_hit(drv.state(), "host:copy_invite")
    if h_inv:
        drv.click(h_inv["nx"], h_inv["ny"])
        drv.step(2)
        if is_desktop:
            t.check("?room=" in drv.get_clipboard(), "Copy Invite copies room URL to clipboard", drv.get_clipboard())
    h_fly = find_hit(drv.state(), "fly_island:0")
    if h_fly:
        drv.click(h_fly["nx"], h_fly["ny"])
        drv.step(4)
        t.check(not drv.state()["ui"]["dashOpen"], "Fly To island switches world & closes Dash")

    # Re-open Dash -> Inventory tab
    drv.key("tab")
    drv.step(3)
    h_inv_tab = find_hit(drv.state(), "dash_tab:inventory")
    t.check(h_inv_tab is not None, "Inventory tab hit visible")
    if h_inv_tab:
        drv.click(h_inv_tab["nx"], h_inv_tab["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["dashTab"] == "inventory", "Switched to Inventory tab")
        pre_b2 = drv.state()["bodies"]
        h_sp = find_hit(drv.state(), "spawn_prop")
        t.check(h_sp is not None, "Inventory Spawn Prop button visible")
        if h_sp:
            drv.click(h_sp["nx"], h_sp["ny"])
            drv.step(3)
            t.check(drv.state()["bodies"] > pre_b2, "Inventory tab spawns physics prop", f"{pre_b2}->{drv.state()['bodies']}")

    # Inspector tab: select next slot & jump to Script-Graph
    h_insp_tab = find_hit(drv.state(), "dash_tab:inspector")
    if h_insp_tab:
        drv.click(h_insp_tab["nx"], h_insp_tab["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["dashTab"] == "inspector", "Switched to Inspector tab")
        s0 = drv.state()["selectedSlotId"]
        h_sn = find_hit(drv.state(), "slot_next")
        if h_sn:
            drv.click(h_sn["nx"], h_sn["ny"])
            drv.step(2)
            t.check(drv.state()["selectedSlotId"] != s0, "Inspector slot_next changes selected slot", f"{s0}->{drv.state()['selectedSlotId']}")
        h_og = find_hit(drv.state(), "open_graph")
        if h_og:
            drv.click(h_og["nx"], h_og["ny"])
            drv.step(3)
            t.check(drv.state()["ui"]["graphOpen"] and not drv.state()["ui"]["dashOpen"], "Inspector button jumps to 3D Script-Graph")
            drv.key("escape")
            drv.step(2)

    # Open Dash via I (Inspector hotkey), then Avatar tab
    drv.key("i")
    drv.step(3)
    t.check(drv.state()["ui"]["dashOpen"] and drv.state()["ui"]["dashTab"] == "inspector", "I opens Dash directly on Inspector tab")

    h_av_tab = find_hit(drv.state(), "dash_tab:avatar")
    if h_av_tab:
        drv.click(h_av_tab["nx"], h_av_tab["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["dashTab"] == "avatar", "Switched to Avatar tab")
        for idx, expected_key in [(1, "shino.vrm"), (2, "kai.vrm"), (3, "builtin"), (0, "vita.vrm")]:
            hb = find_hit(drv.state(), f"avatar:{idx}")
            t.check(hb is not None, f"Avatar button avatar:{idx} visible")
            if hb:
                drv.click(hb["nx"], hb["ny"])
                drv.step(14)
                st_av = drv.state()
                t.check(st_av["ui"]["activeAvatarKey"] == expected_key, f"Avatar switched to {expected_key}", st_av["ui"]["activeAvatarKey"])

    # People tab: focus Dash chat input, type & send message
    h_ppl_tab = find_hit(drv.state(), "dash_tab:people")
    if h_ppl_tab:
        drv.click(h_ppl_tab["nx"], h_ppl_tab["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["dashTab"] == "people", "Switched to People tab")
        h_dc = find_hit(drv.state(), "focus:dash_chat")
        t.check(h_dc is not None, "People tab chat input visible")
        if h_dc:
            c0 = drv.state()["chatCount"]
            drv.click(h_dc["nx"], h_dc["ny"])
            drv.step(2)
            t.check(drv.state()["ui"]["focusKind"] == "dash_chat", "Focused Dash chat input")
            drv.type_text("Dash kim~ chat!")
            drv.step(2)
            h_send = find_hit(drv.state(), "send_dash_chat")
            t.check(h_send is not None, "Dash Send button visible")
            if h_send:
                drv.click(h_send["nx"], h_send["ny"])
                drv.step(2)
                st_c = drv.state()
                t.check(st_c["chatCount"] > c0 and "Dash kim~ chat!" in st_c["lastChat"], "Dash People chat sent & recorded", st_c["lastChat"])

    # Settings tab: Time of Day, Toggle Mirror, Toggle Bot, then X close
    h_set_tab = find_hit(drv.state(), "dash_tab:settings")
    if h_set_tab:
        drv.click(h_set_tab["nx"], h_set_tab["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["dashTab"] == "settings", "Switched to Settings tab")
        for tod_i in (1, 2, 0):
            ht = find_hit(drv.state(), f"tod:{tod_i}")
            t.check(ht is not None, f"Settings tod:{tod_i} button visible")
            if ht:
                drv.click(ht["nx"], ht["ny"])
                drv.step(2)
                t.check(drv.state()["tod"] == tod_i, f"Settings switches Time of Day -> {tod_i}", str(drv.state()["tod"]))
        m_pre = drv.state()["mirror"]
        hm = find_hit(drv.state(), "toggle_mirror")
        if hm:
            drv.click(hm["nx"], hm["ny"])
            drv.step(2)
            t.check(drv.state()["mirror"] != m_pre, "Settings toggles Mirror")
        b_pre = drv.state()["bot"]
        hb = find_hit(drv.state(), "toggle_bot")
        if hb:
            drv.click(hb["nx"], hb["ny"])
            drv.step(2)
            t.check(drv.state()["bot"] != b_pre, "Settings toggles Bot")
        drv.shot("dash_settings")

    h_close = find_hit(drv.state(), "close_dash")
    t.check(h_close is not None, "Dash X close button visible")
    if h_close:
        drv.click(h_close["nx"], h_close["ny"])
        drv.step(2)
        t.check(not drv.state()["ui"]["dashOpen"], "Dash X button closes Dash")

    # -------------------------------------------------------------------------
    # 4. 3D Circular Radial Menu (`~` AND Right-Click Tap)
    # -------------------------------------------------------------------------
    drv.key("grave")
    drv.step(3)
    st_r = drv.state()
    t.check(st_r["ui"]["radialOpen"] and st_r["ui"]["radialMenuId"] == "root", "~ opens 3D Circular Radial Menu at root")
    drv.shot("radial_root")

    for sub_act, expected_id in [
        ("sub:tools", "tools"),
        ("sub:emotes", "emotes"),
        ("sub:create", "create"),
        ("sub:world", "world"),
    ]:
        hp = find_hit(drv.state(), sub_act)
        t.check(hp is not None, f"Radial petal {sub_act} projected")
        if hp:
            drv.click(hp["nx"], hp["ny"])
            drv.step(2)
            t.check(drv.state()["ui"]["radialMenuId"] == expected_id, f"Radial entered submenu {expected_id}", drv.state()["ui"]["radialMenuId"])
            if expected_id != "world":
                hub = find_hit(drv.state(), "radial_hub")
                t.check(hub is not None, "Radial center hub visible")
                if hub:
                    drv.click(hub["nx"], hub["ny"])
                    drv.step(2)
                    t.check(drv.state()["ui"]["radialMenuId"] == "root", f"Radial center hub returned to root from {expected_id}")

    # Click leaf action inside `world` submenu (`tod:1`)
    h_leaf = find_hit(drv.state(), "tod:1")
    t.check(h_leaf is not None, "Radial World submenu leaf tod:1 visible")
    if h_leaf:
        drv.click(h_leaf["nx"], h_leaf["ny"])
        drv.step(2)
        st_l = drv.state()
        t.check((not st_l["ui"]["radialOpen"]) and st_l["tod"] == 1, "Radial leaf action executes & dismisses radial")

    # Right-click tap (<7px move) opens Radial; clicking outside dismisses
    drv.click(0.5, 0.5, btn=2)
    drv.step(3)
    t.check(drv.state()["ui"]["radialOpen"], "Right-click tap opens Radial Menu")
    drv.click(0.04, 0.04, btn=0)
    drv.step(2)
    t.check(not drv.state()["ui"]["radialOpen"], "Clicking outside dismisses Radial Menu")

    # -------------------------------------------------------------------------
    # 5. 3D Floating Quick-Chat Pill (`Enter`)
    # -------------------------------------------------------------------------
    c_pre = drv.state()["chatCount"]
    drv.key("enter")
    drv.step(3)
    t.check(drv.state()["ui"]["chatOpen"] and drv.state()["ui"]["textFocused"], "Enter opens & focuses Quick-Chat Pill")
    drv.type_text("kim~ tab! café?")
    drv.key("backspace")
    drv.step(2)
    drv.shot("quick_chat")
    st_qc = drv.state()
    t.check(
        st_qc["ui"]["chatOpen"] and not st_qc["ui"]["graphOpen"] and not st_qc["ui"]["dashOpen"]
        and not st_qc["ui"]["radialOpen"] and st_qc["ui"]["chatDraft"].endswith("café"),
        "Quick-Chat accepts UTF-8 + kim~ + Backspace without triggering hotkeys",
        st_qc["ui"]["chatDraft"]
    )
    drv.key("enter")
    drv.step(2)
    st_sent = drv.state()
    t.check(
        (not st_sent["ui"]["chatOpen"]) and (not st_sent["ui"]["textFocused"])
        and st_sent["chatCount"] > c_pre,
        "Quick-Chat Enter sends message & closes pill"
    )

    # Cancel with Esc
    c_pre2 = drv.state()["chatCount"]
    drv.key("enter")
    drv.step(2)
    drv.type_text("cancel me")
    drv.key("escape")
    drv.step(2)
    t.check((not drv.state()["ui"]["chatOpen"]) and drv.state()["chatCount"] == c_pre2, "Quick-Chat Esc cancels without sending")

    # -------------------------------------------------------------------------
    # 6. 3D Niri-Tiled Script-Graph (`K`) — FULL STRESS TEST!
    # -------------------------------------------------------------------------
    drv.key("k")
    drv.step(4)
    st_g = drv.state()
    t.check(st_g["ui"]["graphOpen"] and st_g["ui"]["graphTiles"] >= 3, "K opens 3D Niri-Tiled Script-Graph", str(st_g["ui"]))

    # Focus a visible code tile body
    h_tile = find_hit(st_g, "focus_tile:", prefix=True)
    t.check(h_tile is not None, "Script-Graph code tile body projected on screen")
    if h_tile:
        drv.click(h_tile["nx"], h_tile["ny"])
        drv.step(2)
        st_f = drv.state()
        t.check(
            st_f["ui"]["textFocused"] and st_f["ui"]["focusKind"] == "tile",
            "Clicking tile body sets textFocused==true & focusKind=='tile'",
            str(st_f["ui"])
        )
        orig_src = st_f["ui"]["focusedSource"]

        # Move to end of first line, insert newline + comment containing ALL hotkeys: k, i, m, a, c, ~, Tab
        drv.key("home")
        drv.key("end")
        drv.key("enter")
        drv.key("tab")
        drv.type_text("// kimac~XYZ")
        drv.key("backspace")
        drv.key("left")
        drv.key("delete")
        drv.key("right")
        drv.key("up")
        drv.key("down")
        drv.step(2)
        st_t = drv.state()
        t.check(
            st_t["ui"]["graphOpen"] and st_t["ui"]["textFocused"]
            and not st_t["ui"]["dashOpen"] and not st_t["ui"]["radialOpen"]
            and "// kimac~X" in st_t["ui"]["focusedSource"],
            "Typing k/i/m/a/c/~/Tab/Enter/Backspace/Delete/Arrows/Home/End works without closing or glitching Script-Graph",
            f"open={st_t['ui']['graphOpen']} foc={st_t['ui']['textFocused']} src={st_t['ui']['focusedSource']!r}"
        )
        drv.shot("script_graph_typed")

        # Ctrl+A + Ctrl+C + Ctrl+V paste test (save & restore valid code!)
        drv.key("a", ctrl=True)
        drv.step(1)
        t.check(drv.state()["ui"]["selectAll"], "Ctrl+A activates selectAll on focused tile")
        drv.key("c", ctrl=True)
        drv.step(1)
        if is_desktop:
            t.check("// kimac~X" in drv.get_clipboard(), "Ctrl+C copies focused tile source to clipboard")
        # Clear selectAll with right arrow, add comment via Ctrl+V paste!
        drv.key("right")
        drv.key("end")
        drv.paste(" /*pasted*/")
        drv.step(2)
        st_p2 = drv.state()
        t.check(
            st_p2["ui"]["graphOpen"] and st_p2["ui"]["textFocused"] and "/*pasted*/" in st_p2["ui"]["focusedSource"],
            "Ctrl+V pastes cleanly into focused code tile",
            st_p2["ui"]["focusedSource"][-60:]
        )
        # Restore clean original source via Ctrl+A + paste so Hot-Reload compiles cleanly
        drv.key("a", ctrl=True)
        drv.paste(orig_src)
        drv.step(2)

    # Click `->` wire / goto link chip inside a tile
    h_wire = find_hit(drv.state(), "wire_chip:", prefix=True)
    if h_wire:
        prev_tid = drv.state()["ui"]["focusTileId"]
        drv.click(h_wire["nx"], h_wire["ny"])
        drv.step(4)
        st_w = drv.state()
        t.check(
            st_w["ui"]["graphOpen"] and (st_w["ui"]["focusTileId"] != prev_tid or abs(st_w["ui"]["graphRailTarget"]) > 0.01),
            "Wire goto link jumps focus/rail to target tile",
            f"{prev_tid}->{st_w['ui']['focusTileId']} rail={st_w['ui']['graphRailTarget']}"
        )

    # Drag a tile header across screen -> verify floating==true, smooth motion, no NaN!
    st_pre_drag = drv.state()
    h_dt = find_hit(st_pre_drag, "drag_tile:", prefix=True)
    t.check(h_dt is not None, "Script-Graph tile drag header projected on screen")
    if h_dt:
        ti_drag = int(h_dt["a"].split(":")[1])
        pos_before = st_pre_drag["tiles"][ti_drag]["pos"]
        target_nx = 0.25 if h_dt["nx"] > 0.5 else 0.72
        target_ny = 0.28
        drv.drag(h_dt["nx"], h_dt["ny"], target_nx, target_ny, steps=10)
        st_after_drag = drv.state()
        tile_after = st_after_drag["tiles"][ti_drag]
        pos_after = tile_after["pos"]
        moved = vec_dist(pos_before, pos_after)
        t.check(
            tile_after["floating"] and vec_finite(pos_after) and 0.04 < moved < 3.5 and not st_after_drag["ui"]["dragging"],
            "Dragging tile header floats & moves tile smoothly without NaN or flying away",
            f"floating={tile_after['floating']} moved={moved:.3f} {pos_before}->{pos_after}"
        )
        drv.shot("script_graph_dragged")

    # Click Retile (Reset Layout) -> assert floatingTiles == 0!
    h_retile = find_hit(drv.state(), "sg_retile")
    t.check(h_retile is not None, "Script-Graph Retile button visible")
    if h_retile:
        drv.click(h_retile["nx"], h_retile["ny"])
        drv.step(18)
        st_rt = drv.state()
        t.check(st_rt["ui"]["floatingTiles"] == 0, "Retile snaps all floating tiles cleanly back onto arc", str(st_rt["ui"]["floatingTiles"]))
        drv.shot("script_graph_retiled")

    # Click `+ New fn` -> assert new tile spawns & focuses cleanly!
    pre_tiles = drv.state()["ui"]["graphTiles"]
    h_new = find_hit(drv.state(), "sg_new_fn")
    t.check(h_new is not None, "+ New fn button visible")
    if h_new:
        drv.click(h_new["nx"], h_new["ny"])
        drv.step(18)
        st_nf = drv.state()
        t.check(
            st_nf["ui"]["graphTiles"] == pre_tiles + 1 and st_nf["ui"]["focusTileId"].startswith("tile_helper_"),
            "+ New fn spawns & focuses new helper tile cleanly",
            f"tiles {pre_tiles}->{st_nf['ui']['graphTiles']} focus={st_nf['ui']['focusTileId']}"
        )
        drv.shot("script_graph_new_fn")

    # Click Hot-Reload button AND press Ctrl+Enter -> assert clean compile on GbcVm!
    h_rel = find_hit(drv.state(), "sg_reload")
    t.check(h_rel is not None, "Hot-Reload button visible")
    if h_rel:
        drv.click(h_rel["nx"], h_rel["ny"])
        drv.step(3)
        st_rl = drv.state()
        t.check(
            (not st_rl["ui"]["graphStatusErr"]) and ("Hot-reloaded" in st_rl["ui"]["graphStatus"]),
            "Hot-Reload button compiles & reloads cleanly on GbcVm",
            st_rl["ui"]["graphStatus"]
        )

    drv.key("enter", ctrl=True)
    drv.step(3)
    st_ce = drv.state()
    t.check(
        (not st_ce["ui"]["graphStatusErr"]) and ("Hot-reloaded" in st_ce["ui"]["graphStatus"]),
        "Ctrl+Enter compiles & reloads cleanly on GbcVm",
        st_ce["ui"]["graphStatus"]
    )

    # Syntax error feedback test (graceful, zero crash!)
    h_t2 = find_hit(drv.state(), "focus_tile:", prefix=True)
    if h_t2:
        drv.click(h_t2["nx"], h_t2["ny"])
        drv.step(1)
        drv.type_text(" @@@ BROKEN_SYNTAX {{{ ")
        drv.key("enter", ctrl=True)
        drv.step(3)
        st_err = drv.state()
        t.check(
            st_err["ui"]["graphOpen"] and st_err["ui"]["graphStatusErr"],
            "Syntax error reports diagnostic gracefully without crashing",
            st_err["ui"]["graphStatus"]
        )

    # Click Preset button -> rebuilds cleanly with valid preset!
    h_pre = find_hit(drv.state(), "sg_preset")
    t.check(h_pre is not None, "Preset script button visible")
    if h_pre:
        drv.click(h_pre["nx"], h_pre["ny"])
        drv.step(4)
        st_pr = drv.state()
        t.check(
            st_pr["ui"]["graphOpen"] and not st_pr["ui"]["graphStatusErr"] and st_pr["ui"]["graphTiles"] >= 3,
            "Preset script button rebuilds graph cleanly",
            f"tiles={st_pr['ui']['graphTiles']} status={st_pr['ui']['graphStatus']}"
        )

    # Mouse wheel glides Niri rail smoothly
    r0 = drv.state()["ui"]["graphRailTarget"]
    for _ in range(3):
        drv.wheel(-2)
        drv.step(2)
    drv.step(12)
    st_rw = drv.state()
    t.check(
        abs(st_rw["ui"]["graphRailTarget"] - r0) > 0.3 and abs(st_rw["ui"]["graphRailOffset"] - r0) > 0.2,
        "Mouse wheel glides Niri script rail smoothly",
        f"target {r0}->{st_rw['ui']['graphRailTarget']} offset={st_rw['ui']['graphRailOffset']}"
    )

    # Click tile body -> click outside -> blurs text focus while keeping Script-Graph open
    h_t3 = find_hit(drv.state(), "focus_tile:", prefix=True)
    if h_t3:
        drv.click(h_t3["nx"], h_t3["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["textFocused"], "Focused tile before click-outside check")
        drv.click(0.02, 0.96, btn=0)
        drv.step(2)
        st_co = drv.state()
        t.check(st_co["ui"]["graphOpen"] and not st_co["ui"]["textFocused"], "Clicking outside tile blurs focus while keeping Script-Graph open")

    # Esc once (blur text focus) vs Esc twice (close Script-Graph)
    h_t4 = find_hit(drv.state(), "focus_tile:", prefix=True)
    if h_t4:
        drv.click(h_t4["nx"], h_t4["ny"])
        drv.step(2)
        t.check(drv.state()["ui"]["textFocused"], "Focused tile before Esc-blur check")
        drv.key("escape")
        drv.step(2)
        st_e1 = drv.state()
        t.check(st_e1["ui"]["graphOpen"] and not st_e1["ui"]["textFocused"], "First Esc blurs text focus while keeping Script-Graph open")
    drv.key("escape")
    drv.step(2)
    t.check(not drv.state()["ui"]["graphOpen"], "Second Esc closes Script-Graph cleanly")

    if is_desktop:
        drv.click(0.5, 0.5, btn=0)
        drv.step(2)
        t.check(drv.state()["pointerLocked"], "Clicking viewport after closing Script-Graph re-captures cursor")
        drv.key("escape")
        drv.step(1)


# =============================================================================
# Desktop Always-On MCP Server Tests (`127.0.0.1:<port>`)
# =============================================================================

def run_desktop_mcp_tests(drv: DesktopDriver, t: TestRunner):
    port = drv.mcp_port
    t.check(port > 0, "Desktop MCP server bound to local port", str(port))
    if port <= 0:
        return
    base = f"http://127.0.0.1:{port}"

    def http_get(path: str):
        with urllib.request.urlopen(base + path, timeout=5) as r:
            return r.status, json.loads(r.read().decode("utf-8"))

    def mcp_rpc(mid: int, method: str, params=None):
        body = {"jsonrpc": "2.0", "id": mid, "method": method}
        if params is not None:
            body["params"] = params
        req = urllib.request.Request(
            base + "/mcp",
            data=json.dumps(body).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read().decode("utf-8"))

    code, health = http_get("/health")
    t.check(code == 200 and health.get("ok") is True, "MCP GET /health returns ok:true", str(health))

    code, init_r = mcp_rpc(1, "initialize", {"protocolVersion": "2024-11-05"})
    t.check(code == 200 and "serverInfo" in init_r.get("result", {}), "MCP initialize succeeds", str(init_r))

    code, list_r = mcp_rpc(2, "tools/list", {})
    names = {x["name"] for x in list_r.get("result", {}).get("tools", [])}
    required = {
        "nexus_db_stats", "nexus_list_slots", "nexus_spawn_prop",
        "nexus_set_time_of_day", "nexus_set_script", "nexus_run_gbc",
    }
    t.check(required.issubset(names), "MCP tools/list exposes all required tools", str(names))

    def call_tool(cid: int, name: str, args: dict):
        c, resp = mcp_rpc(cid, "tools/call", {"name": name, "arguments": args})
        res = resp.get("result", {})
        txt = res.get("content", [{}])[0].get("text", "")
        is_err = bool(res.get("isError", False))
        return c, is_err, txt

    c, err, txt = call_tool(3, "nexus_db_stats", {})
    t.check(c == 200 and not err and "merkle" in txt, "MCP nexus_db_stats succeeds", txt[:120])

    c, err, txt = call_tool(4, "nexus_list_slots", {})
    slots = json.loads(txt) if txt.startswith("[") else []
    t.check(c == 200 and not err and len(slots) >= 1, "MCP nexus_list_slots returns live slots", f"count={len(slots)}")

    b_before = drv.state()["bodies"]
    c, err, txt = call_tool(5, "nexus_spawn_prop", {"shape": 1, "x": 1.0, "y": 2.5, "z": 1.0})
    drv.step(2)
    b_after = drv.state()["bodies"]
    t.check(c == 200 and not err and b_after > b_before, "MCP nexus_spawn_prop spawns live body", f"{b_before}->{b_after}")

    c, err, txt = call_tool(6, "nexus_set_time_of_day", {"time": "night"})
    t.check(c == 200 and not err and drv.state()["tod"] == 2, "MCP nexus_set_time_of_day(night) updates sky", str(drv.state()["tod"]))
    c, err, txt = call_tool(7, "nexus_set_time_of_day", {"time": "noon"})
    t.check(c == 200 and not err and drv.state()["tod"] == 1, "MCP nexus_set_time_of_day(noon) updates sky", str(drv.state()["tod"]))

    src = "let mut x: i64 = 1;\nfn on_start() { set_ui_text(\"MCP Live\"); }\n"
    c, err, txt = call_tool(8, "nexus_set_script", {"source": src})
    t.check(c == 200 and not err and '"ok":true' in txt, "MCP nexus_set_script hot-reloads cleanly", txt)

    gbc_hex = build_minimal_gbc1_answer42_hex()
    c, err, txt = call_tool(9, "nexus_run_gbc", {"gbc_hex": gbc_hex, "export_sym": "answer", "fuel": 5000})
    gbc_res = json.loads(txt) if txt.startswith("{") else {}
    t.check(
        c == 200 and not err and gbc_res.get("status") == "OK" and gbc_res.get("value") == 42,
        "MCP nexus_run_gbc executes ABI-3 GBC1 bytecode (answer()==42)",
        txt
    )


def main():
    ap = argparse.ArgumentParser(description="Nexus Unified E2E Interaction Test Suite")
    ap.add_argument("--platform", choices=["all", "desktop", "web"], default="all")
    ap.add_argument("--desktop-bin", default=DEFAULT_DESKTOP_BIN)
    ap.add_argument("--out-dir", default="/tmp/nexus-e2e")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    all_runners = []

    if args.platform in ("all", "desktop"):
        print("\n=== [1/2] Running E2E Interaction Suite on Native GPU Desktop GL ===")
        t_desk = TestRunner("DESKTOP")
        all_runners.append(t_desk)
        drv = DesktopDriver(args.desktop_bin, os.path.join(args.out_dir, "desktop"))
        try:
            run_unified_interactions(drv, t_desk)
            run_desktop_mcp_tests(drv, t_desk)
            t_desk.check(len(drv.gl_errors) == 0, "Zero OpenGL errors during entire session", str(drv.gl_errors))
        finally:
            drv.close()

    if args.platform in ("all", "web"):
        print("\n=== [2/2] Running E2E Interaction Suite on Web (Headless Chromium WebGL2 1440x900) ===")
        t_web = TestRunner("WEB")
        all_runners.append(t_web)
        drv = WebDriver(os.path.join(args.out_dir, "web"))
        try:
            run_unified_interactions(drv, t_web)
            drv._drain_events()
            t_web.check(len(drv.console_errors) == 0, "Zero browser console errors", str(drv.console_errors))
            t_web.check(len(drv.page_errors) == 0, "Zero uncaught page exceptions", str(drv.page_errors))
            t_web.check(len(drv.http_errors) == 0, "Zero 404/HTTP errors", str(drv.http_errors))
        finally:
            drv.close()

    total_pass = sum(r.passed for r in all_runners)
    total_fail = sum(r.failed for r in all_runners)
    print(f"\n=== E2E SUMMARY: {total_pass} passed, {total_fail} failed | screenshots in {args.out_dir} ===")
    for r in all_runners:
        for f in r.failures:
            print(f"  FAILURE: {f}", file=sys.stderr)
    sys.exit(0 if total_fail == 0 else 1)


if __name__ == "__main__":
    main()
