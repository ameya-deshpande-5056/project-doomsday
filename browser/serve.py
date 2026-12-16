#!/usr/bin/env python3
"""PROJECT DOOMSDAY - local offline server for the browser backend.

Serves only the ./browser directory on 127.0.0.1. It adds COOP/COEP headers so
that SharedArrayBuffer (WebAssembly multithreading) is available. No external
resources are used or proxied.

Usage:
  python3 serve.py [--port 8765] [--model-dir /path/to/gguf/models]

If --model-dir is given, files under that directory are also served read-only
at /models/<filename> (used by the automated browser test page only).
"""
import argparse
import http.server
import os
import socketserver
import sys
import urllib.parse

APP_DIR = os.path.dirname(os.path.abspath(__file__))


class Handler(http.server.SimpleHTTPRequestHandler):
    model_dir = None

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=APP_DIR, **kwargs)

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cross-Origin-Resource-Policy", "cross-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, fmt, *args):
        sys.stderr.write("[serve] " + (fmt % args) + "\n")

    def _serve_model(self, rel):
        if not self.model_dir:
            self.send_error(404, "No model directory configured")
            return
        name = os.path.basename(urllib.parse.unquote(rel))
        path = os.path.realpath(os.path.join(self.model_dir, name))
        root = os.path.realpath(self.model_dir)
        if not path.startswith(root + os.sep) or not os.path.isfile(path):
            self.send_error(404, "Model not found")
            return
        size = os.path.getsize(path)
        range_header = self.headers.get("Range")
        start, end = 0, size - 1
        status = 200
        if range_header and range_header.startswith("bytes="):
            try:
                spec = range_header[6:].split(",")[0]
                a, b = spec.split("-", 1)
                if a:
                    start = int(a)
                    end = int(b) if b else size - 1
                else:
                    start = size - int(b)
                    end = size - 1
                end = min(end, size - 1)
                if start < 0 or start > end:
                    raise ValueError("bad range")
                status = 206
            except Exception:
                self.send_error(416, "Invalid range")
                return
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        if status == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.end_headers()
        remaining = end - start + 1
        with open(path, "rb") as f:
            f.seek(start)
            while remaining > 0:
                chunk = f.read(min(1024 * 1024, remaining))
                if not chunk:
                    break
                try:
                    self.wfile.write(chunk)
                except (BrokenPipeError, ConnectionResetError):
                    return
                remaining -= len(chunk)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path.startswith("/models/"):
            self._serve_model(parsed.path[len("/models/"):])
            return
        super().do_GET()

    def do_HEAD(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path.startswith("/models/"):
            # Reuse the GET path headers but do not send the body.
            if not self.model_dir:
                self.send_error(404)
                return
            name = os.path.basename(urllib.parse.unquote(parsed.path[len("/models/"):]))
            path = os.path.realpath(os.path.join(self.model_dir, name))
            if not path.startswith(os.path.realpath(self.model_dir) + os.sep) or not os.path.isfile(path):
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(os.path.getsize(path)))
            self.end_headers()
            return
        super().do_HEAD()


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    ap = argparse.ArgumentParser(description="PROJECT DOOMSDAY offline local server")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--model-dir", default=None, help="read-only directory exposed at /models/ (for tests)")
    args = ap.parse_args()
    Handler.model_dir = args.model_dir
    with Server(("127.0.0.1", args.port), Handler) as httpd:
        url = f"http://127.0.0.1:{args.port}/"
        print(f"PROJECT DOOMSDAY browser backend: {url}")
        print("Press Ctrl+C to stop. Serving files from:", APP_DIR)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nStopped.")


if __name__ == "__main__":
    main()
