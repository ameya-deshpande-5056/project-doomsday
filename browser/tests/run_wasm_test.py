#!/usr/bin/env python3
"""PROJECT DOOMSDAY - automated browser WASM inference test.

Starts the local server, launches headless Chrome, opens tests/wasm-test.html
and waits for the page to report its result through the DevTools protocol.

Requires: google-chrome (or chromium) and the Python 'websockets' package.
Usage: python3 tests/run_wasm_test.py [--model SmolLM2-...gguf] [--ctx 256] [--tokens 8]
"""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
BROWSER_DIR = os.path.dirname(HERE)
ROOT = os.path.dirname(BROWSER_DIR)
FIXTURES = os.path.join(ROOT, "tests", "fixtures")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def chrome_binary():
    for name in ("google-chrome", "chromium", "chromium-browser"):
        p = shutil.which(name)
        if p:
            return p
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="SmolLM2-135M-Instruct-Q4_K_M.gguf")
    ap.add_argument("--ctx", type=int, default=256)
    ap.add_argument("--tokens", type=int, default=8)
    ap.add_argument("--timeout", type=int, default=180)
    args = ap.parse_args()

    chrome = chrome_binary()
    if not chrome:
        print("SKIP: Chrome/Chromium not found")
        return 77
    try:
        from websockets.sync.client import connect
    except Exception as e:
        print("SKIP: python websockets package not available:", e)
        return 77

    app_port = free_port()
    cdp_port = free_port()
    profile = tempfile.mkdtemp(prefix="doomsday-chrome-")
    server = subprocess.Popen(
        [sys.executable, os.path.join(BROWSER_DIR, "serve.py"), "--port", str(app_port), "--model-dir", FIXTURES],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    proc = None
    try:
        # Wait for the local server.
        for _ in range(50):
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{app_port}/index.html", timeout=1).read(16)
                break
            except Exception:
                time.sleep(0.1)
        else:
            print("FAIL: local server did not start")
            return 1

        proc = subprocess.Popen([
            chrome, "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
            "--disable-background-networking", "--disable-component-update", "--disable-sync",
            "--disable-extensions", "--metrics-recording-only", "--disable-default-apps",
            "--disable-features=Translate,MediaRouter,OptimizationHints",
            f"--remote-debugging-port={cdp_port}", f"--user-data-dir={profile}", "about:blank",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        ws_url = None
        for _ in range(100):
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{cdp_port}/json/version", timeout=1) as r:
                    info = json.loads(r.read().decode())
                ws_url = info.get("webSocketDebuggerUrl")
                if ws_url:
                    break
            except Exception:
                time.sleep(0.1)
        if not ws_url:
            print("FAIL: Chrome DevTools endpoint did not start")
            return 1

        target = f"http://127.0.0.1:{app_port}/tests/wasm-test.html?model={args.model}&ctx={args.ctx}&tokens={args.tokens}"
        browser_ws = ws_url.replace("127.0.0.1", "127.0.0.1")
        with connect(browser_ws, max_size=20 * 1024 * 1024, open_timeout=10) as ws:
            msg_id = 0
            def call(method, params=None):
                nonlocal msg_id
                msg_id += 1
                ws.send(json.dumps({"id": msg_id, "method": method, "params": params or {}}))
                while True:
                    resp = json.loads(ws.recv())
                    if resp.get("id") == msg_id:
                        return resp
            t = call("Target.createTarget", {"url": target})
            target_id = t["result"]["targetId"]
            # Attach to the page target with flatten sessions.
            a = call("Target.attachToTarget", {"targetId": target_id, "flatten": True})
            session_id = a["result"]["sessionId"]

            def eval_js(expr):
                nonlocal msg_id
                msg_id += 1
                ws.send(json.dumps({"id": msg_id, "method": "Runtime.evaluate",
                                    "params": {"expression": expr, "returnByValue": True},
                                    "sessionId": session_id}))
                while True:
                    resp = json.loads(ws.recv())
                    if resp.get("id") == msg_id:
                        return resp

            deadline = time.time() + args.timeout
            result_text = ""
            title = ""
            while time.time() < deadline:
                r = eval_js("document.title + '\\n' + ((document.getElementById('result')||{}).textContent||'')")
                val = r.get("result", {}).get("result", {}).get("value", "")
                if "\n" in val:
                    title, result_text = val.split("\n", 1)
                if title in ("RESULT_OK", "RESULT_FAIL"):
                    break
                time.sleep(0.5)
            log_r = eval_js("((document.getElementById('log')||{}).textContent||'').slice(-900)")
            log_tail = log_r.get("result", {}).get("result", {}).get("value", "")
            print("page log tail:\n" + log_tail)
            if title == "RESULT_OK":
                print("PASS: browser WASM inference")
                print(result_text)
                return 0
            print("FAIL: browser WASM inference did not succeed")
            print(result_text or "(no result yet)")
            return 1
    finally:
        if proc is not None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except Exception:
                proc.kill()
        server.terminate()
        try:
            server.wait(timeout=3)
        except Exception:
            server.kill()
        shutil.rmtree(profile, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
