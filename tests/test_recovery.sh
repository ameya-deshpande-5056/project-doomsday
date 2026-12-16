#!/usr/bin/env bash
# PROJECT DOOMSDAY - clean-room style recovery test.
# Copies DOOMSDAY to a new location (like an external drive on a new machine), runs only
# the copied CLI with a fresh HOME/data directory, no reference to the repository, then
# tests docs, model discovery, isolated inference, chat persistence, export, and an
# offline rebuild from the preserved source archives.
#
# Usage: tests/test_recovery.sh [DOOMSDAY dir] [--skip-rebuild]
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG_SRC="${1:-$ROOT/DOOMSDAY}"
SKIP_REBUILD=0
[ "${2:-}" = "--skip-rebuild" ] && SKIP_REBUILD=1

if [ ! -d "$PKG_SRC" ]; then echo "ERROR: DOOMSDAY package not found: $PKG_SRC (run scripts/build_doomsday.sh)"; exit 2; fi
FIXTURE="$ROOT/tests/fixtures/SmolLM2-135M-Instruct-Q4_K_M.gguf"
if [ ! -f "$FIXTURE" ]; then echo "SKIP: test model fixture not found: $FIXTURE"; exit 77; fi

TMP="$(mktemp -d /tmp/doomsday-recovery-XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
PASS=0; FAIL=0
pass() { PASS=$((PASS+1)); echo "PASS: $1"; }
fail() { FAIL=$((FAIL+1)); echo "FAIL: $1"; }
check() { local d="$1"; shift; if "$@" >/dev/null 2>&1; then pass "$d"; else fail "$d"; fi; }
contains() { if printf '%s' "$3" | grep -qF -- "$2"; then pass "$1"; else fail "$1 (missing: $2)"; fi; }

echo "== Copying package to simulate an external drive on a new machine"
cp -a "$PKG_SRC" "$TMP/drive"
chmod +x "$TMP/drive/application/linux/doomsday" "$TMP/drive/application/linux/doomsday-gui.sh" 2>/dev/null || true
mkdir -p "$TMP/home" "$TMP/models" "$TMP/work"
cp "$FIXTURE" "$TMP/models/test-model.gguf"
CLI="$TMP/drive/application/linux/doomsday"

# Minimal environment: no repo paths, fresh HOME, fresh data dir, only system PATH.
run_clean() {
  env -i HOME="$TMP/home" PATH="/usr/local/bin:/usr/bin:/bin" \
      DOOMSDAY_DATA_DIR="$TMP/home/data" "$CLI" "$@"
}
cd "$TMP/work" || exit 1

echo "== 1. Verify integrity with the copied CLI only"
OUT="$(run_clean verify-package "$TMP/drive" 2>&1)"; RC=$?
contains "verify-package reports PASS" "Result: PASS" "$OUT"
if [ $RC -eq 0 ]; then pass "verify-package exit code 0"; else fail "verify-package exit code $RC"; fi

echo "== 2. Read offline documentation"
OUT="$(run_clean docs recovery.md 2>&1)"
contains "offline recovery guide readable from package" "Recovery Guide" "$OUT"
OUT="$(run_clean docs offline-build.md 2>&1)"
contains "offline build guide readable from package" "Offline Build Guide" "$OUT"

echo "== 3. Discover and inspect a model"
OUT="$(run_clean --model-dir "$TMP/models" models 2>&1)"
contains "model discovered on simulated drive" "test-model.gguf" "$OUT"
OUT="$(run_clean inspect "$TMP/models/test-model.gguf" --ctx 512 2>&1)"
contains "inspect works offline" "Architecture: llama" "$OUT"

echo "== 4. Run inference with network isolation"
OUT="$(run_clean --model-dir "$TMP/models" --isolate-network run -m test-model.gguf -p "Hello" --ctx 512 -n 8 --temp 0 --threads 4 2>"$TMP/run.err")"
if [ -n "$OUT" ]; then pass "one-shot generation streams text"; else fail "one-shot generation produced no text"; fi
contains "one-shot stats present" "generated 8 tokens" "$(cat "$TMP/run.err")"
OUT="$(run_clean --isolate-network network-audit --json 2>&1)"
contains "recovered network isolation selftest passes" '"selftest_ok": true' "$OUT"

echo "== 5. Chat, save, export, restart and recover"
printf 'What is 2 plus 2?\n/exit\n' | env -i HOME="$TMP/home" PATH="/usr/local/bin:/usr/bin:/bin" \
  DOOMSDAY_DATA_DIR="$TMP/home/data" "$CLI" --model-dir "$TMP/models" chat -m test-model.gguf \
  -c recovery-chat --ctx 512 -n 8 --temp 0 --threads 4 >"$TMP/chat.out" 2>"$TMP/chat.err"
check "conversation file exists on local data dir" test -f "$TMP/home/data/conversations/recovery-chat.json"
OUT="$(run_clean conv show recovery-chat --json 2>&1)"
contains "conversation survives restart (user turn)" '"role": "user"' "$OUT"
contains "conversation survives restart (assistant turn)" '"role": "assistant"' "$OUT"
check "Markdown export" run_clean conv export recovery-chat --format md --out "$TMP/export/chat.md"
check "JSON export" run_clean conv export recovery-chat --format json --out "$TMP/export/chat.json"
contains "exported Markdown is readable" "What is 2 plus 2?" "$(cat "$TMP/export/chat.md")"
OUT="$(run_clean conv import "$TMP/export/chat.json" 2>&1)"
contains "import into fresh conversation works" "Imported conversation as" "$OUT"

echo "== 6. GUI launcher smoke test (if bundled)"
if [ -x "$TMP/drive/application/linux/doomsday-gui.sh" ]; then
  if env -i HOME="$TMP/home" PATH="/usr/local/bin:/usr/bin:/bin" QT_QPA_PLATFORM=offscreen \
      timeout 25 "$TMP/drive/application/linux/doomsday-gui.sh" --data-dir "$TMP/home/data" \
      --model-dir "$TMP/models" --smoke-test >"$TMP/gui.out" 2>"$TMP/gui.err"; then
    pass "GUI launcher + bundled Qt libraries start headless smoke test"
  else
    echo "  GUI stderr: $(tail -2 "$TMP/gui.err" | tr '\n' ' ')"
    fail "GUI launcher smoke test"
  fi
else
  fail "GUI launcher missing from package"
fi

echo "== 7. Offline rebuild from preserved source archives"
if [ "$SKIP_REBUILD" = "1" ]; then
  echo "SKIP: offline rebuild (requested)"
else
  if DOOMSDAY_BUILD_GUI=OFF bash "$TMP/drive/inference/llama.cpp/build-scripts/build_offline.sh" \
       "$TMP/rebuild" "$TMP/drive" >"$TMP/rebuild.log" 2>&1; then
    if [ -x "$TMP/rebuild/build/doomsday" ]; then
      OUT="$("$TMP/rebuild/build/doomsday" --version 2>&1)"
      contains "rebuilt CLI reports version" "PROJECT DOOMSDAY" "$OUT"
      OUT="$(env -i HOME="$TMP/home" PATH="/usr/local/bin:/usr/bin:/bin" DOOMSDAY_DATA_DIR="$TMP/rebuild-data" \
        "$TMP/rebuild/build/doomsday" --isolate-network run -m "$TMP/models/test-model.gguf" \
        -p "Hello" --ctx 512 -n 4 --temp 0 --threads 4 --json 2>/dev/null)"
      contains "rebuilt CLI runs inference offline" '"ok": true' "$OUT"
    else
      fail "rebuilt CLI binary missing"
    fi
  else
    echo "  --- rebuild log tail ---"; tail -12 "$TMP/rebuild.log"
    fail "offline rebuild from source archives"
  fi
fi

echo "----------------------------------------------"
echo "Recovery tests: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
