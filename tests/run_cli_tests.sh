#!/usr/bin/env bash
# PROJECT DOOMSDAY - CLI integration tests.
# Usage: run_cli_tests.sh <path-to-doomsday> <source-root>
set -u

CLI="${1:?usage: run_cli_tests.sh <doomsday> <source-root>}"
ROOT="${2:?usage: run_cli_tests.sh <doomsday> <source-root>}"
FIXTURES="$ROOT/tests/fixtures"
MODEL="$FIXTURES/SmolLM2-135M-Instruct-Q4_K_M.gguf"

if [ ! -f "$MODEL" ]; then
  echo "SKIP: fixture model not found: $MODEL"
  exit 77
fi

TMP="$(mktemp -d /tmp/doomsday-cli-test-XXXXXX)"
export DOOMSDAY_DATA_DIR="$TMP/data"
export DOOMSDAY_DOCS_DIR="$ROOT/docs"
PASS=0
FAIL=0
SKIP=0

pass() { PASS=$((PASS + 1)); echo "PASS: $1"; }
fail() { FAIL=$((FAIL + 1)); echo "FAIL: $1"; }
skip() { SKIP=$((SKIP + 1)); echo "SKIP: $1"; }
check() { # check <description> <command...>
  local desc="$1"; shift
  if "$@" >/dev/null 2>&1; then pass "$desc"; else fail "$desc"; fi
}
contains() { # contains <description> <needle> <haystack>
  if printf '%s' "$3" | grep -qF -- "$2"; then pass "$1"; else fail "$1 (missing: $2)"; fi
}

MODEL_DIR_ARGS=(--model-dir "$FIXTURES")

# --- version / help ---
OUT="$("$CLI" --version 2>&1)"; contains "version prints PROJECT DOOMSDAY" "PROJECT DOOMSDAY" "$OUT"
OUT="$("$CLI" --help 2>&1)"; contains "help lists run command" "run -m <model>" "$OUT"

# --- model discovery ---
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" models --json 2>/dev/null)"
contains "models --json lists fixture" "SmolLM2-135M-Instruct-Q4_K_M.gguf" "$OUT"
contains "models --json identifies llama architecture" '"architecture": "llama"' "$OUT"
contains "models --json records capabilities" '"capabilities": {' "$OUT"
check "models discovers fixture without --model-dir after config" "$CLI" --data-dir "$TMP/data2" config add-model-dir "$FIXTURES"
OUT="$("$CLI" --data-dir "$TMP/data2" models 2>/dev/null)"; contains "models uses configured directory" "SmolLM2-135M-Instruct-Q4_K_M.gguf" "$OUT"

# --- inspect ---
OUT="$("$CLI" inspect "$MODEL" --ctx 512 2>&1)"
contains "inspect shows architecture" "Architecture: llama (supported" "$OUT"
contains "inspect shows quantization" "Quantization: Q4_K_M" "$OUT"
contains "inspect prints metadata-derived capabilities" "Capabilities (metadata-derived" "$OUT"
contains "inspect prints input modalities from metadata" "  input modalities: text" "$OUT"
contains "inspect prints output modalities from metadata" "  output modalities: text" "$OUT"
contains "inspect prints memory estimate" "KV cache (est.):" "$OUT"
contains "inspect reports fit against RAM" "available RAM:" "$OUT"
OUT="$("$CLI" inspect "$MODEL" --ctx 512 --json 2>/dev/null)"
contains "inspect --json includes metadata" '"tokenizer.chat_template"' "$OUT"
contains "inspect --json records capabilities" '"capabilities": {' "$OUT"
contains "inspect --json records input modalities" '"input_modalities": [' "$OUT"
contains "inspect --json records metadata architecture in capabilities" '"architecture": "llama"' "$OUT"

# Misleading filename with normal metadata must not invent image/audio capabilities.
ln -s "$MODEL" "$TMP/vision-audio-tool-embedding-model.gguf"
OUT="$("$CLI" inspect "$TMP/vision-audio-tool-embedding-model.gguf" --json 2>/dev/null)"
contains "capabilities JSON keeps only metadata modality" '"text"' "$OUT"
if printf '%s' "$OUT" | grep -qE '"(image|audio|vision|video|tool)"'; then
  fail "capabilities JSON must not infer features from the filename"
else
  pass "capabilities JSON does not infer features from the filename"
fi
OUT="$("$CLI" inspect "$TMP/vision-audio-tool-embedding-model.gguf" 2>&1)"
if printf '%s' "$OUT" | grep -qE '^  (input|output) modalities: .*(image|audio|vision|video|tool)'; then
  fail "capabilities text must not infer features from the filename"
else
  pass "capabilities text does not infer features from the filename"
fi

# --- verify ---
EXPECTED="$(sha256sum "$MODEL" | awk '{print $1}')"
OUT="$("$CLI" verify "$MODEL" 2>/dev/null)"
contains "verify computes SHA-256 matching sha256sum" "$EXPECTED" "$OUT"
check "verify --sha256 accepts matching hash" "$CLI" verify "$MODEL" --sha256 "$EXPECTED"
"$CLI" verify "$MODEL" --sha256 "0000000000000000000000000000000000000000000000000000000000000000" >/dev/null 2>&1
if [ $? -eq 3 ]; then pass "verify rejects wrong hash with exit 3"; else fail "verify wrong hash exit code"; fi

# --- one-shot inference ---
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "Hello" --ctx 512 -n 8 --temp 0 --seed 1 --threads 4 2>"$TMP/run.err")"
if [ -n "$OUT" ]; then pass "run streams non-empty text to stdout"; else fail "run produced no text"; fi
contains "run reports stats on stderr" "generated" "$(cat "$TMP/run.err")"
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "Hello" --ctx 512 -n 8 --temp 0 --seed 1 --threads 4 --json 2>/dev/null)"
contains "run --json ok=true" '"ok": true' "$OUT"
contains "run --json reports generated tokens" '"generated_tokens"' "$OUT"
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "Hello" --ctx 512 -n 4 --temp 0 --raw 2>/dev/null)"
if [ -n "$OUT" ]; then pass "raw prompt mode generates text"; else fail "raw prompt mode generated nothing"; fi

# --- chat + conversation persistence ---
printf 'What is two plus two?\n/exit\n' | "$CLI" "${MODEL_DIR_ARGS[@]}" chat -m "$MODEL" -c testconv --ctx 512 -n 12 --temp 0 --seed 1 >"$TMP/chat.out" 2>"$TMP/chat.err"
check "chat created conversation file" test -f "$TMP/data/conversations/testconv.json"
OUT="$("$CLI" conv show testconv --json 2>/dev/null)"
contains "saved conversation has user message" '"role": "user"' "$OUT"
contains "saved conversation has assistant message" '"role": "assistant"' "$OUT"
contains "saved conversation has content" 'What is two plus two?' "$OUT"
OUT="$("$CLI" conv list 2>/dev/null)"; contains "conv list shows saved conversation" "testconv" "$OUT"
check "conv export md writes file" "$CLI" conv export testconv --format md --out "$TMP/conv.md"
contains "exported markdown contains heading" "# What is two plus two?" "$(cat "$TMP/conv.md")"
check "conv export json writes file" "$CLI" conv export testconv --format json --out "$TMP/conv.json"
OUT="$("$CLI" conv import "$TMP/conv.json" 2>/dev/null)"
contains "conv import creates a conversation" "Imported conversation as" "$OUT"
IMPORTED_ID="$(printf '%s' "$OUT" | awk '{print $4}' | tr -d '()')"
check "imported conversation exists" test -f "$TMP/data/conversations/$IMPORTED_ID.json"

# One-shot saving to a new conversation, then reading it back after "restart" (new process).
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "Say hello" -c testconv2 --ctx 512 -n 6 --temp 0 --json 2>/dev/null)"
contains "run --conversation saves conversation id" '"conversation": "testconv2"' "$OUT"
OUT="$("$CLI" conv show testconv2 --json 2>/dev/null)"
contains "conversation survived process restart" '"id": "testconv2"' "$OUT"

# --- configuration / profiles ---
check "config set temperature" "$CLI" config set defaults.temperature 0.5
OUT="$("$CLI" config get defaults.temperature 2>/dev/null)"; contains "config get returns saved value" "0.5" "$OUT"
check "profile set max_tokens" "$CLI" profile set "$MODEL" max_tokens 4
OUT="$("$CLI" profile show "$MODEL" --json 2>/dev/null)"; contains "profile show reflects override" '"max_tokens": 4' "$OUT"
check "profile reset" "$CLI" profile reset "$MODEL"
OUT="$("$CLI" profile show "$MODEL" --json 2>/dev/null)"
if printf '%s' "$OUT" | grep -q '"max_tokens": 0'; then pass "profile reset restores defaults"; else fail "profile reset restores defaults"; fi

# --- diagnostics and network audit ---
OUT="$("$CLI" diagnostics 2>/dev/null)"
contains "diagnostics prints app info" "PROJECT DOOMSDAY diagnostics" "$OUT"
contains "diagnostics lists no network code" "no network code is linked into the CLI" "$OUT"
OUT="$("$CLI" --isolate-network network-audit --json 2>/dev/null)"
contains "isolated network-audit selftest passes" '"selftest_ok": true' "$OUT"
contains "isolated network-audit active" '"isolation_active": true' "$OUT"
OUT="$("$CLI" network-audit --json 2>/dev/null)"
contains "non-isolated network-audit reports inactive" '"isolation_active": false' "$OUT"
OUT="$("$CLI" --isolate-network run -m "$MODEL" -p "Hi" --ctx 256 -n 3 --temp 0 --json 2>/dev/null)"
contains "inference works with network isolation enabled" '"ok": true' "$OUT"

# --- offline test via network namespace (if permitted) ---
if unshare -n true >/dev/null 2>&1; then
  if unshare -n "$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "Hi" --ctx 256 -n 3 --temp 0 --json >"$TMP/netns.out" 2>"$TMP/netns.err"; then
    contains "inference works with no network interfaces (unshare -n)" '"ok": true' "$(cat "$TMP/netns.out")"
  else
    fail "inference failed under unshare -n: $(tail -2 "$TMP/netns.err")"
  fi
else
  skip "unshare -n not permitted on this machine"
fi

# --- syscall-level network audit with strace (if available) ---
if command -v strace >/dev/null 2>&1; then
  strace -f -e trace=network -o "$TMP/net.log" "$CLI" --isolate-network run -m "$MODEL" -p "Hi" --ctx 256 -n 3 --temp 0 >/dev/null 2>&1
  if grep -Eq '(socket|connect|sendto|recvfrom|bind|listen|accept)\(' "$TMP/net.log"; then
    fail "strace found network syscalls: $(grep -E '(socket|connect|sendto|recvfrom|bind|listen|accept)\(' "$TMP/net.log" | head -3)"
  else
    pass "strace: zero network syscalls during isolated inference"
  fi
else
  skip "strace not installed"
fi

# --- failure handling ---
echo "not a gguf" > "$TMP/broken.gguf"
if "$CLI" inspect "$TMP/broken.gguf" >/dev/null 2>&1; then fail "broken GGUF should fail inspect"; else pass "broken GGUF fails cleanly"; fi
if "$CLI" run -m "$TMP/broken.gguf" -p "hi" >/dev/null 2>&1; then fail "broken GGUF should fail run"; else pass "broken GGUF fails run"; fi
if "$CLI" "${MODEL_DIR_ARGS[@]}" run -m "no-such-model-xyz" -p "hi" >/dev/null 2>&1; then fail "missing model should fail"; else pass "missing model fails cleanly"; fi
LONG_PROMPT="$(printf 'hello %.0s' $(seq 1 120))"
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "$LONG_PROMPT" --ctx 32 -n 4 2>&1)"; RC=$?
if [ $RC -ne 0 ]; then pass "too-long prompt fails cleanly"; else fail "too-long prompt should fail"; fi
OUT="$("$CLI" "${MODEL_DIR_ARGS[@]}" run -m "$MODEL" -p "hi" --ctx 512 -n 4 --threads 2 --temp 0 --json 2>/dev/null)"
contains "generation after failures still works (model switch/unload path)" '"ok": true' "$OUT"

# --- docs / knowledge ---
OUT="$("$CLI" docs 2>/dev/null)"; contains "docs lists bundled documentation" "recovery.md" "$OUT"
mkdir -p "$DOOMSDAY_DATA_DIR/knowledge"
printf 'Solar power is useful during grid failure.\nWater storage matters.\n' > "$DOOMSDAY_DATA_DIR/knowledge/notes.txt"
OUT="$("$CLI" knowledge search water 2>/dev/null)"; contains "knowledge search finds local text" "notes.txt:2" "$OUT"
OUT="$("$CLI" knowledge list 2>/dev/null)"; contains "knowledge list shows document" "notes.txt" "$OUT"

# --- knowledge base / RAG CLI ---
KBDOC="$TMP/kb-notes.txt"
printf 'Solar power is useful during grid failure.\nWater storage matters.\n' > "$KBDOC"
"$CLI" kb collections create kbtest >/dev/null 2>&1
"$CLI" kb import "$KBDOC" --collection kbtest >/dev/null 2>&1
OUT="$("$CLI" run -m "$MODEL" -p "What does the document say about water?" --ctx 512 -n 8 --temp 0 --kb --kb-collection kbtest --kb-context-chars 80 --json 2>/dev/null)"
contains "KB run --json ok" '"ok": true' "$OUT"
contains "KB run records hybrid retrieval" '"kb_retrieval_mode": "hybrid"' "$OUT"
contains "KB run cites imported document" '"title": "kb-notes.txt"' "$OUT"
# RAG alias flags
OUT="$("$CLI" run -m "$MODEL" -p "What does the document say about water?" --ctx 512 -n 8 --temp 0 --rag --rag-collection kbtest --rag-context-chars 80 --json 2>/dev/null)"
contains "RAG alias run cites imported document" '"title": "kb-notes.txt"' "$OUT"
# collection selection
printf 'Alpha only content.\n' > "$TMP/alpha.txt"
printf 'Beta only content.\n' > "$TMP/beta.txt"
"$CLI" kb collections create alpha >/dev/null 2>&1
"$CLI" kb collections create beta >/dev/null 2>&1
"$CLI" kb import "$TMP/alpha.txt" --collection alpha >/dev/null 2>&1
"$CLI" kb import "$TMP/beta.txt" --collection beta >/dev/null 2>&1
OUT="$("$CLI" run -m "$MODEL" -p "What does beta say?" --ctx 512 -n 8 --temp 0 --kb --kb-collection beta --kb-context-chars 80 --json 2>/dev/null)"
contains "KB collection selection cites beta document" '"title": "beta.txt"' "$OUT"
# bounded context flag is accepted
OUT="$("$CLI" run -m "$MODEL" -p "What does alpha say?" --ctx 512 -n 8 --temp 0 --kb --kb-collection alpha --kb-context-chars 20 --json 2>/dev/null)"
contains "KB bounded context run succeeds" '"ok": true' "$OUT"

# --- context strategies ---
LONG_CTX_PROMPT="$(python3 -c "print(' '.join(['word']*220))")"
"$CLI" run -m "$MODEL" -p "Hello" -c ctxstrat --ctx 256 -n 64 --temp 0 >/dev/null 2>&1
OUT="$("$CLI" run -m "$MODEL" -p "$LONG_CTX_PROMPT" -c ctxstrat --ctx 256 -n 4 --temp 0 --context-strategy stop 2>&1)"; RC=$?
if [ $RC -ne 0 ]; then pass "context strategy stop fails on overflow"; else fail "context strategy stop should fail"; fi
contains "context strategy stop reports strategy" "strategy=stop" "$OUT"
OUT="$("$CLI" run -m "$MODEL" -p "$LONG_CTX_PROMPT" -c ctxstrat --ctx 256 -n 4 --temp 0 --context-strategy omit_older 2>&1)"; RC=$?
if [ $RC -eq 0 ]; then pass "context strategy omit_older succeeds"; else fail "context strategy omit_older failed: $OUT"; fi
contains "context strategy omit_older reports omission" "omitted" "$OUT"
OUT="$("$CLI" run -m "$MODEL" -p "$LONG_CTX_PROMPT" -c ctxstrat --ctx 256 -n 4 --temp 0 --context-strategy new_conversation 2>&1)"; RC=$?
if [ $RC -eq 0 ]; then pass "context strategy new_conversation succeeds"; else fail "context strategy new_conversation failed: $OUT"; fi
contains "context strategy new_conversation reports new conversation" "started a new conversation" "$OUT"

echo "----------------------------------------------"
echo "CLI tests: $PASS passed, $FAIL failed, $SKIP skipped"
rm -rf "$TMP"
if [ $FAIL -ne 0 ]; then exit 1; fi
exit 0
