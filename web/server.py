"""Loopback HTTP bridge for a single native workbench. Python standard library only."""
import argparse
from collections import deque

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
import os
from pathlib import Path
import re
import signal
import subprocess
import threading
import time
from urllib.parse import parse_qs, urlsplit
from uuid import uuid4

WEB = Path(__file__).resolve().parent
ROOT = WEB.parent
STORE = ROOT / "build" / "workbench"
ASSETS = {"index.html", "workbench.css", "ui.js", "app.js", "brand.svg"}
MAX_UPLOAD = 64 * 1024 * 1024


def choice(value, options):
    if value not in options:
        raise ValueError("选项无效")
    return value


def whole(value, low, high):
    text = str(value)
    if not text.isascii() or not text.isdecimal() or not low <= int(text) <= high:
        raise ValueError(f"请输入 {low} 到 {high} 之间的整数")
    return int(text)


class Run:
    def __init__(self, config):
        self.id = uuid4().hex
        self.folder = STORE / "runs" / self.id
        self.folder.mkdir(parents=True)
        self.config = config
        self.state = "running"
        self.error = ""
        self.proof = {}
        self.started = time.time()
        self.count = self.bytes = 0
        self.rows = deque(maxlen=6000)
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.process = None
        self.thread = None

    def emit(self, row):
        line = (json.dumps(row, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n").encode()
        self.journal.write(line)
        self.journal.flush()
        with self.lock:
            self.rows.append(row)
            self.count += 1
            self.bytes += len(line)

    def native(self, argv):
        options = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == "nt" else {}
        diagnostic = self.folder / "engine.log"
        with diagnostic.open("wb") as errors, subprocess.Popen(
            argv, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=errors, **options
        ) as process:
            with self.lock:
                self.process = process
            if self.stop.is_set():
                self.cancel()
            try:
                for line in process.stdout:
                    self.emit(json.loads(line))
                code = process.wait()
            finally:
                if process.poll() is None:
                    process.terminate()
                process.wait()
                with self.lock:
                    self.process = None
        if code and not self.stop.is_set():
            with diagnostic.open("rb") as stream:
                stream.seek(max(0, diagnostic.stat().st_size - 1600))
                detail = stream.read().decode("utf-8", errors="replace").strip()
            raise RuntimeError(detail or f"引擎退出，状态码 {code}")

    def cancel(self):
        self.stop.set()
        with self.lock:
            process = self.process
        if process is None or process.poll() is not None:
            return
        try:
            process.send_signal(signal.CTRL_BREAK_EVENT if os.name == "nt" else signal.SIGINT)
        except OSError:
            if process.poll() is None:
                process.terminate()
        def finish():
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
        threading.Thread(target=finish, daemon=True).start()

    def view(self, run_id, after):
        with self.lock:
            base = self.count - len(self.rows)
            reset = run_id != self.id or not base <= after <= self.count
            start = base if reset else after
            end = min(self.count, start + 300)
            rows = list(self.rows)[start-base:end-base] if start != end else []
            return dict(id=self.id, state=self.state, error=self.error, config=self.config,
                        started=self.started, count=self.count, start=start, next=end,
                        reset=reset, rows=rows, proof=self.proof)


class Desk:
    def __init__(self, adapter, binary):
        self.adapter = adapter
        self.binary = binary
        self.run = None
        self.lock = threading.Lock()

    def sources(self):
        items = self.adapter.sources()
        imports = STORE / "imports"
        for path in sorted(imports.glob("*.jsonl"), key=lambda p: p.stat().st_mtime, reverse=True):
            items["import/" + path.name] = (path.name.split("_", 1)[-1], path)
        return items

    def start(self, data):
        with self.lock:
            if self.run and self.run.state == "running":
                raise BlockingIOError("当前会话仍在运行")
            config = self.adapter.configure({**self.adapter.DEFAULTS, **data})
            source = None
            if config["mode"] == "replay":
                item = self.sources().get(config["source"])
                if not item:
                    raise ValueError("找不到这份录制")
                config["label"], source = item
            run = Run(config)
            self.run = run
            def worker():
                error, proof = "", {}
                try:
                    if not self.binary.is_file():
                        raise ValueError(f"找不到 {self.binary.name}，请先构建 Release 程序或用 --engine 指定路径")
                    with (run.folder / "events.jsonl").open("xb") as run.journal:
                        proof = self.adapter.execute(run, self.binary, source) or {}
                except Exception as exc:
                    error = str(exc) or type(exc).__name__
                with run.lock:
                    run.error, run.proof = error, proof
                    run.state = "stopped" if run.stop.is_set() else ("error" if error else "done")
            run.thread = threading.Thread(target=worker, name="engine-" + run.id[:8], daemon=True)
            run.thread.start()
            return run

    def upload(self, stream, size, name):
        if not 0 < size <= MAX_UPLOAD:
            raise ValueError("录制文件应为 1 字节至 64 MiB 的 JSONL")
        filename = Path(name.replace("\\", "/")).name
        stem = re.sub(r'[^\w.()-]+', '-', Path(filename).stem)[:78].strip(".-") or "recording"
        dest = STORE / "imports" / f"{uuid4().hex}_{stem}.jsonl"
        dest.parent.mkdir(exist_ok=True, parents=True)
        partial = dest.with_suffix(".part")
        try:
            with partial.open("xb+") as output:
                remaining = size
                while remaining:
                    chunk = stream.read(min(65536, remaining))
                    if not chunk:
                        raise ValueError("文件传输中断")
                    output.write(chunk)
                    remaining -= len(chunk)

                # Read the entire bounded request before replying so a rejected import
                # still delivers its error to a browser that is sending the request body.
                if Path(filename).suffix.lower() != ".jsonl":
                    raise ValueError("请选择 .jsonl 录制文件")
                output.seek(0)
                try:
                    header = json.loads(output.readline(16384))
                except (ValueError, UnicodeDecodeError):
                    raise ValueError("文件开头缺少有效的 JSONL 录制头") from None
                if (not isinstance(header, dict) or header.get("kind") != "header"
                        or header.get("format") != self.adapter.FORMAT):
                    raise ValueError("录制格式与当前工作台不匹配")
            partial.replace(dest)
        finally:
            partial.unlink(missing_ok=True)
        return "import/" + dest.name


class Handler(BaseHTTPRequestHandler):
    @property
    def desk(self):
        return self.server.desk

    def log_message(self, fmt, *args):
        pass

    def reply(self, status, body, content_type="application/json; charset=utf-8"):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False, allow_nan=False).encode()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def route(self, method):
        target = urlsplit(self.path)
        query = parse_qs(target.query)
        param = lambda key, default="": query.get(key, [default])[0]
        port = self.server.server_port
        host = self.headers.get("Host", "")
        if host not in {f"127.0.0.1:{port}", f"localhost:{port}"}:
            return self.reply(403, {"error": "仅接受本机访问"})
        origin = self.headers.get("Origin")
        if method == "POST" and origin and origin != "http://" + host:
            return self.reply(403, {"error": "请求来源无效"})
        run = self.desk.run
        if method == "GET":
            if target.path == "/api/info":
                sources = [{"id": key, "name": v[0]} for key, v in self.desk.sources().items()]
                return self.reply(200, dict(sources=sources, engine=self.desk.binary.name, defaults=self.desk.adapter.DEFAULTS))
            if target.path == "/api/state":
                return self.reply(200, run.view(param("id"), whole(param("after","0"), 0, 2**53)))
            if target.path == "/api/export":
                if param("id") != run.id:
                    return self.reply(409, {"error": "会话已更换"})
                with run.lock:
                    size = run.bytes
                if not size:
                    return self.reply(404, {"error": "本次会话还没有日志"})
                with (run.folder / "events.jsonl").open("rb") as log:
                    self.send_response(200)
                    self.send_header("Content-Type", "application/x-ndjson")
                    self.send_header("Content-Disposition", f'attachment; filename="{self.desk.adapter.NAME}-{run.id[:8]}.jsonl"')
                    self.send_header("Content-Length", str(size))
                    self.end_headers()
                    while size:
                        chunk = log.read(min(size, 65536))
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                        size -= len(chunk)
                return
            name = "index.html" if target.path == "/" else target.path.lstrip("/")
            if name in ASSETS:
                mime = {"app.js":"text/javascript", "ui.js":"text/javascript"}.get(name) or mimetypes.guess_type(name)[0]
                return self.reply(200, (WEB / name).read_bytes(), (mime or "text/plain") + "; charset=utf-8")
        elif target.path == "/api/upload":
            size = whole(self.headers.get("Content-Length",""), 1, MAX_UPLOAD)
            return self.reply(201, {"source": self.desk.upload(self.rfile, size, param("name"))})
        elif target.path in ("/api/run", "/api/stop"):
            if self.headers.get_content_type() != "application/json":
                return self.reply(415, {"error":"需要 JSON 请求"})
            size = whole(self.headers.get("Content-Length",""), 1, 8192)
            data = json.loads(self.rfile.read(size))
            if not isinstance(data, dict):
                raise ValueError("参数格式无效")
            if target.path == "/api/run":
                return self.reply(201, {"id": self.desk.start(data).id})
            if data.get("id") != run.id:
                raise BlockingIOError("会话已更换")
            if run.state == "running":
                run.cancel()
            return self.reply(200, {"id": run.id})
        self.reply(404, {"error": "页面不存在"})

    def dispatch(self, method):
        try:
            self.route(method)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except BlockingIOError as err:
            self.reply(409, {"error": str(err)})
        except (ValueError, TypeError, UnicodeError) as err:
            self.reply(400, {"error": str(err)})
        except OSError as err:
            self.reply(500, {"error": str(err)})

    def do_GET(self):
        self.dispatch("GET")

    def do_POST(self):
        self.dispatch("POST")


def launch(adapter):
    parser = argparse.ArgumentParser(description=adapter.NAME + " web workbench")
    parser.add_argument("--port", type=int, default=adapter.PORT)
    parser.add_argument("--engine", type=Path)
    args = parser.parse_args()
    candidates = [ROOT / "build/Release" / (adapter.BINARY + ".exe"), ROOT / "build" / adapter.BINARY,
                  ROOT / "build" / (adapter.BINARY + ".exe")]
    binary = args.engine or next((p for p in candidates if p.is_file()), candidates[0])
    desk = Desk(adapter, binary.resolve())
    with ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as httpd:
        httpd.desk = desk
        desk.start({})
        print(f"{adapter.NAME} http://127.0.0.1:{httpd.server_port}", flush=True)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            if desk.run.state == "running":
                desk.run.cancel()
                desk.run.thread.join(timeout=8)
