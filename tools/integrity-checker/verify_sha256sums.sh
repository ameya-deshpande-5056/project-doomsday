#!/usr/bin/env bash
# PROJECT DOOMSDAY - verify SHA256SUMS without needing the application.
# Usage: verify_sha256sums.sh [DOOMSDAY dir]
set -u
DIR="${1:-.}"
cd "$DIR" || { echo "ERROR: cannot enter $DIR" >&2; exit 2; }
if [ ! -f SHA256SUMS ]; then
  echo "ERROR: SHA256SUMS not found in $(pwd)" >&2
  exit 2
fi

if [ -x ./application/linux/doomsday ]; then
  ./application/linux/doomsday verify-package .
  exit $?
fi

if command -v sha256sum >/dev/null 2>&1; then
  if sha256sum -c SHA256SUMS; then
    echo "Result: PASS"
    exit 0
  else
    echo "Result: FAIL"
    exit 1
  fi
fi

if command -v python3 >/dev/null 2>&1; then
  python3 - <<'PY'
import hashlib, os, sys
bad = 0
ok = 0
with open("SHA256SUMS", "r", encoding="utf-8") as f:
    for raw in f:
        line = raw.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            print("malformed line:", line); bad += 1; continue
        expected, rel = parts[0].lower(), parts[1].strip()
        if rel.startswith("*"):
            rel = rel[1:]
        if rel.startswith("./"):
            rel = rel[2:]
        if not os.path.isfile(rel):
            print("MISSING:", rel); bad += 1; continue
        h = hashlib.sha256()
        with open(rel, "rb") as g:
            for chunk in iter(lambda: g.read(1 << 20), b""):
                h.update(chunk)
        if h.hexdigest() != expected:
            print("MISMATCH:", rel); bad += 1
        else:
            ok += 1
print(f"Files OK: {ok}, failures: {bad}")
print("Result:", "PASS" if bad == 0 else "FAIL")
sys.exit(0 if bad == 0 else 1)
PY
  exit $?
fi

echo "ERROR: neither the packaged CLI, sha256sum, nor python3 is available." >&2
echo "Use any SHA-256 tool to compare each file with SHA256SUMS." >&2
exit 2
