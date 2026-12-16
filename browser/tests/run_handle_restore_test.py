#!/usr/bin/env python3
"""PROJECT DOOMSDAY - File System Access handle restore test (Chrome).

Runs the real browser UI on a private nested X display (Xephyr), selects the
fixture GGUF model through Chrome's File System Access picker, closes Chrome
completely, starts Chrome again with the same profile, and clicks
"Load remembered". It clicks Allow on Chrome's file permission prompt, then
checks that the model loads from the restored handle.

Requires: google-chrome (or chromium), Xephyr, xdotool, a window manager
(metacity) and the Python 'websockets' package.
Usage: python3 tests/run_handle_restore_test.py [--model SmolLM2-...gguf] [--timeout 180]
"""
import argparse
import json
import os
import shutil
import signal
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


def free_display():
    for n in range(90, 130):
        if not os.path.exists(f"/tmp/.X{n}-lock") and not os.path.exists(f"/tmp/.X11-unix/X{n}"):
            return n
    raise RuntimeError("no free X display number")


def chrome_binary():
    for name in ("google-chrome", "chromium", "chromium-browser"):
        p = shutil.which(name)
        if p:
            return p
    return None


def stop(proc):
    if proc is None:
        return
    try:
        os.killpg(proc.pid, signal.SIGTERM)
    except Exception:
        pass
    try:
        proc.wait(timeout=5)
    except Exception:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except Exception:
            pass


class CDP:
    def __init__(self, ws_url):
        from websockets.sync.client import connect
        self.ws = connect(ws_url, max_size=20 * 1024 * 1024, open_timeout=10)
        self.msg_id = 0

    def call(self, method, params=None):
        self.msg_id += 1
        self.ws.send(json.dumps({"id": self.msg_id, "method": method, "params": params or {}}))
        while True:
            resp = json.loads(self.ws.recv())
            if resp.get("id") == self.msg_id:
                return resp

    def eval(self, expr, await_promise=False):
        r = self.call("Runtime.evaluate", {"expression": expr, "returnByValue": True, "awaitPromise": await_promise})
        return r.get("result", {}).get("result", {}).get("value")

    def click(self, element_id):
        pos = json.loads(self.eval(
            "JSON.stringify((()=>{const b=document.getElementById(%s).getBoundingClientRect();"
            "return {x:b.x+b.width/2,y:b.y+b.height/2};})())" % json.dumps(element_id)))
        for t in ("mouseMoved", "mousePressed", "mouseReleased"):
            self.call("Input.dispatchMouseEvent",
                      {"type": t, "x": pos["x"], "y": pos["y"], "button": "left", "clickCount": 1})
        return pos

    def close(self):
        try:
            self.ws.close()
        except Exception:
            pass


HANDLE_INFO_JS = """(async()=>{
  const db = await new Promise((res,rej)=>{const r=indexedDB.open('doomsday-browser',1);
    r.onsuccess=()=>res(r.result);r.onerror=()=>rej(r.error);});
  const h = await new Promise((res,rej)=>{const tx=db.transaction('file-handles','readonly');
    const q=tx.objectStore('file-handles').get('last-model');
    q.onsuccess=()=>res(q.result);q.onerror=()=>rej(q.error);});
  const p = h && h.queryPermission ? await h.queryPermission({mode:'read'}) : 'n/a';
  return JSON.stringify({name: h ? h.name : null, kind: h ? h.kind : null, permission: p});
})()"""


def xdo(display, *args):
    subprocess.run(["xdotool", *args], env={**os.environ, "DISPLAY": display},
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


def wait_for(fn, timeout, interval=0.3):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            last = fn()
            if last:
                return last
        except Exception:
            pass
        time.sleep(interval)
    return last


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="SmolLM2-135M-Instruct-Q4_K_M.gguf")
    ap.add_argument("--timeout", type=int, default=180)
    args = ap.parse_args()

    model_path = os.path.join(FIXTURES, args.model)
    if not os.path.isfile(model_path):
        print("SKIP: fixture model not found:", model_path)
        return 77
    chrome = chrome_binary()
    if not chrome:
        print("SKIP: Chrome/Chromium not found")
        return 77
    for tool in ("Xephyr", "xdotool"):
        if not shutil.which(tool):
            print(f"SKIP: {tool} not found")
            return 77
    try:
        from websockets.sync.client import connect  # noqa: F401
    except Exception as e:
        print("SKIP: python websockets package not available:", e)
        return 77
    wm = shutil.which("metacity")

    app_port = free_port()
    cdp_port = free_port()
    disp = f":{free_display()}"
    profile = tempfile.mkdtemp(prefix="doomsday-chrome-handle-")
    procs = []
    try:
        xephyr = subprocess.Popen(
            ["Xephyr", disp, "-screen", "1280x900", "-nolisten", "tcp", "-ac"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        procs.append(xephyr)
        if not wait_for(
            lambda: subprocess.run(["xdpyinfo"], env={**os.environ, "DISPLAY": disp},
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0,
            8, 0.2):
            print("FAIL: nested X display did not start")
            return 1
        if wm:
            procs.append(subprocess.Popen(
                [wm, "--sm-disable", "--replace"], env={**os.environ, "DISPLAY": disp},
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True))
            time.sleep(0.5)

        server = subprocess.Popen(
            [sys.executable, os.path.join(BROWSER_DIR, "serve.py"), "--port", str(app_port)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
        procs.append(server)
        for _ in range(50):
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{app_port}/index.html", timeout=1).read(16)
                break
            except Exception:
                time.sleep(0.1)
        else:
            print("FAIL: local server did not start")
            return 1

        page_url = f"http://127.0.0.1:{app_port}/index.html"
        chrome_env = {**os.environ, "DISPLAY": disp, "GTK_USE_PORTAL": "0",
                      "DBUS_SESSION_BUS_ADDRESS": "unix:path=/tmp/doomsday-no-dbus"}
        chrome_cmd = [
            chrome, "--user-data-dir=" + profile, "--no-first-run", "--no-default-browser-check",
            "--disable-sync", "--disable-background-networking", "--disable-component-update",
            "--disable-default-apps", "--disable-extensions",
            "--disable-features=Translate,MediaRouter,OptimizationHints", "--password-store=basic",
            "--window-position=0,0", "--window-size=1280,880",
            f"--remote-debugging-port={cdp_port}", page_url,
        ]

        def start_chrome():
            p = subprocess.Popen(chrome_cmd, env=chrome_env, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL, start_new_session=True)
            procs.append(p)
            deadline = time.time() + 20
            while time.time() < deadline:
                try:
                    lst = json.load(urllib.request.urlopen(f"http://127.0.0.1:{cdp_port}/json/list", timeout=1))
                    pages = [x for x in lst if x.get("type") == "page" and "index.html" in x.get("url", "")]
                    if pages:
                        return p, pages[0]
                except Exception:
                    pass
                time.sleep(0.3)
            raise RuntimeError("Chrome page target did not start")

        def wait_status_loaded(cdp, timeout):
            deadline = time.time() + timeout
            status = ""
            while time.time() < deadline:
                status = cdp.eval("document.getElementById('model-status').textContent") or ""
                if status.startswith("Model loaded:"):
                    return status
                time.sleep(0.5)
            return status

        # ---- Session 1: choose the model through the real file picker ----
        proc, page = start_chrome()
        cdp = CDP(page["webSocketDebuggerUrl"])
        picker = wait_for(lambda: (lambda v: v if v == "function" else None)(
            cdp.eval("typeof window.showOpenFilePicker")), 20)
        print("picker API:", picker)
        if picker != "function":
            print("page debug:", cdp.eval("location.href + ' | ' + document.readyState + ' | ' + document.title"))
            print("FAIL: showOpenFilePicker is not available in this Chrome")
            return 1

        def find_dialog():
            out = subprocess.run(
                ["xdotool", "search", "--onlyvisible", "--name", "Select a file that this site can read"],
                env={**os.environ, "DISPLAY": disp}, capture_output=True, text=True).stdout.split()
            return out[0] if out else None

        cdp.click("pick-btn")
        wid = wait_for(find_dialog, 10)
        if not wid:
            print("FAIL: file picker dialog did not appear")
            return 1
        xdo(disp, "windowactivate", "--sync", wid, "sleep", "0.4", "key", "ctrl+l", "sleep", "0.4")
        xdo(disp, "type", "--delay", "12", model_path)
        time.sleep(0.3)
        xdo(disp, "key", "Return")
        status = wait_status_loaded(cdp, args.timeout)
        print("session 1 status:", status)
        if not status.startswith("Model loaded:"):
            print("FAIL: model did not load after picking the file")
            return 1
        stored = json.loads(cdp.eval(HANDLE_INFO_JS, await_promise=True))
        remembered = cdp.eval("document.getElementById('remembered-btn').textContent + '|' + "
                              "document.getElementById('remembered-btn').classList.contains('hidden')")
        print("session 1 stored handle:", stored, "button:", remembered)
        if stored.get("kind") != "file" or stored.get("name") != args.model:
            print("FAIL: FileSystemFileHandle was not stored in IndexedDB")
            return 1

        # Close Chrome fully (not just the tab) before restarting it.
        ver = json.load(urllib.request.urlopen(f"http://127.0.0.1:{cdp_port}/json/version", timeout=2))
        bcdp = CDP(ver["webSocketDebuggerUrl"])
        try:
            bcdp.call("Browser.close")
        except Exception:
            pass
        bcdp.close()
        cdp.close()
        try:
            proc.wait(timeout=10)
        except Exception:
            stop(proc)
        print("session 1 Chrome exited:", proc.poll() is not None)

        # ---- Session 2: new Chrome process, same profile and origin ----
        proc, page = start_chrome()
        cdp = CDP(page["webSocketDebuggerUrl"])
        wait_for(lambda: cdp.eval("document.readyState") == "complete", 15)
        def remembered_button():
            v = cdp.eval("document.getElementById('remembered-btn').textContent + '|' + "
                         "document.getElementById('remembered-btn').classList.contains('hidden')")
            if v and v.endswith("|false"):
                return v
            return None

        remembered = wait_for(remembered_button, 15)
        print("session 2 remembered button:", remembered)
        if not remembered or args.model not in remembered:
            print("page debug:", cdp.eval("location.href + ' | ' + document.readyState + ' | ' + document.title"))
            print("session 2 handle info:", cdp.eval(HANDLE_INFO_JS, await_promise=True))
            print("FAIL: remembered model button did not appear after restart")
            return 1
        restored = json.loads(cdp.eval(HANDLE_INFO_JS, await_promise=True))
        print("session 2 handle from IndexedDB:", restored)
        if restored.get("name") != args.model or restored.get("kind") != "file":
            print("FAIL: handle did not survive the browser restart")
            return 1

        # Click "Load remembered" (user gesture), then Allow the permission prompt.
        cdp.click("remembered-btn")
        time.sleep(2.0)
        titles = subprocess.run(["xdotool", "search", "--onlyvisible", "--name", "PROJECT DOOMSDAY"],
                                env={**os.environ, "DISPLAY": disp}, capture_output=True, text=True).stdout.split()
        if titles:
            xdo(disp, "windowactivate", "--sync", titles[0], "sleep", "0.3", "key", "Tab", "sleep", "0.3", "key", "Return")
        else:
            xdo(disp, "mousemove", "788", "260", "click", "1")
        status2 = wait_status_loaded(cdp, args.timeout)
        print("session 2 status:", status2)
        if not status2.startswith("Model loaded:"):
            print("FAIL: model did not load from the restored file handle after restart")
            return 1
        final = json.loads(cdp.eval(HANDLE_INFO_JS, await_promise=True))
        print("session 2 handle permission after Allow:", final.get("permission"))
        result = {
            "ok": True,
            "model": args.model,
            "pickerApi": True,
            "storedBeforeRestart": stored,
            "restoredAfterRestart": restored,
            "permissionAfterAllow": final.get("permission"),
            "statusAfterRestart": status2,
        }
        print("PASS: File System Access handle restored after Chrome restart")
        print("RESULT " + json.dumps(result))
        return 0
    finally:
        for p in reversed(procs):
            stop(p)
        shutil.rmtree(profile, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
