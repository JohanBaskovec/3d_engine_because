#!/usr/bin/env bash
# Runs the engine on a virtual X display (Xvfb) for a few seconds, then saves
# a screenshot, prints the window title (fps, draws, lights, exposure) and
# the engine's log. Handy on machines without a display, such as CI or a
# cloud container with a software Vulkan driver (lavapipe).
#
#   tools/headless_run.sh OUT.png SECONDS [engine options...]
#
# Needs Xvfb, xdotool and ImageMagick's `import`. ENGINE overrides the binary
# (default build/engine); DISPLAY_NUM the display (default :99).
set -euo pipefail
[ $# -ge 2 ] || { echo "usage: $0 OUT.png SECONDS [engine options...]" >&2; exit 1; }
out=$1; seconds=$2; shift 2
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
engine=${ENGINE:-$ROOT/build/engine}
display=${DISPLAY_NUM:-:99}
log="${out%.*}.log"

Xvfb "$display" -screen 0 1280x720x24 >/dev/null 2>&1 & xvfb=$!
trap 'kill $xvfb 2>/dev/null; wait $xvfb 2>/dev/null || true' EXIT
sleep 1
DISPLAY=$display "$engine" "$@" >"$log" 2>&1 & app=$!
sleep "$seconds"
window=$(DISPLAY=$display xdotool search --name engine | head -1 || true)
[ -n "$window" ] && echo "title: $(DISPLAY=$display xdotool getwindowname "$window")"
DISPLAY=$display import -window root "$out"
kill $app 2>/dev/null || true
wait $app 2>/dev/null || true
echo "screenshot: $out"
cat "$log"
