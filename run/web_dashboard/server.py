#!/usr/bin/env python3
"""通过标准库 HTTP 服务展示 wlr 写入的最新画面和状态。"""

import argparse
import os
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit


class DashboardHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        route = urlsplit(self.path).path
        if route == "/":
            self.send_asset(Path(__file__).with_name("index.html"), "text/html; charset=utf-8")
        elif route == "/api/status":
            self.send_asset(self.server.data_dir / "status.json", "application/json")
        elif route == "/api/frame.jpg":
            self.send_asset(self.server.data_dir / "frame.jpg", "image/jpeg")
        else:
            self.send_error(404)

    def send_asset(self, path, content_type):
        try:
            with path.open("rb") as asset:
                payload = asset.read()
                modified_ns = os.fstat(asset.fileno()).st_mtime_ns
        except FileNotFoundError:
            self.send_error(503, "Preview not ready")
            return
        except OSError:
            self.send_error(500, "Preview read failed")
            return
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        if path.name == "status.json":
            age_ms = max(0, (time.time_ns() - modified_ns) // 1_000_000)
            self.send_header("X-Preview-Age-Ms", str(age_ms))
        elif path.name == "frame.jpg":
            self.send_header("X-Frame-Version", str(modified_ns))
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def log_message(self, format, *args):
        # 帧轮询频繁，不逐条记录请求。
        pass


def main():
    parser = argparse.ArgumentParser(description="wlr 无屏可视化网页服务")
    parser.add_argument("--host", default="127.0.0.1", help="监听地址")
    parser.add_argument("--port", type=int, default=8080, help="HTTP 端口")
    parser.add_argument(
        "--data-dir", type=Path, default=Path("/dev/shm/wlr_dashboard"), help="wlr 预览数据目录"
    )
    args = parser.parse_args()
    server = ThreadingHTTPServer((args.host, args.port), DashboardHandler)
    server.data_dir = args.data_dir
    print(f"wlr 网页服务：http://{args.host}:{args.port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
