#!/usr/bin/env bash
# PROJECT DOOMSDAY - collect local diagnostics for troubleshooting. Writes to stdout only.
# Nothing is uploaded. Review the text before sharing it.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
CLI=""
for cand in "$HERE/../../application/linux/doomsday" "$HERE/../../build/doomsday" "$(command -v doomsday 2>/dev/null || true)"; do
  if [ -n "$cand" ] && [ -x "$cand" ]; then CLI="$cand"; break; fi
done
echo "== date =="; date -u +"%Y-%m-%dT%H:%M:%SZ"
echo "== system =="; uname -a 2>/dev/null || true
echo "== os-release =="; (grep -E '^(PRETTY_NAME|VERSION_ID)=' /etc/os-release 2>/dev/null || true)
echo "== memory =="; (free -h 2>/dev/null || true)
echo "== compiler =="; (g++ --version 2>/dev/null | head -1 || true)
if [ -n "$CLI" ]; then
  echo "== doomsday diagnostics =="
  "$CLI" diagnostics 2>&1 || true
  echo "== network audit (isolated) =="
  "$CLI" --isolate-network network-audit 2>&1 || true
  echo "== configured models =="
  "$CLI" models 2>&1 || true
else
  echo "doomsday CLI not found next to this tool. Look in application/linux/doomsday."
fi
