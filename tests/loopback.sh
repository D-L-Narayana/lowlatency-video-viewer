#!/usr/bin/env bash
# End-to-end test over the loopback interface: the sender encodes and stamps a test picture, the
# viewer receives and decodes it without a window, and at least 98 % of the decoded frames must
# carry a readable timestamp. Usage: loopback.sh /path/to/video-sender /path/to/video-viewer
set -euo pipefail
SENDER=$1
VIEWER=$2
PORT=${PORT:-5611}

"$SENDER" --port "$PORT" --width 640 --height 360 --bitrate 1500 --seconds 40 > /dev/null &
SENDER_PID=$!
trap 'kill $SENDER_PID 2>/dev/null || true' EXIT

OUT=$("$VIEWER" --uri "udp://127.0.0.1:$PORT" --bench 4 --warmup 1 --json)
echo "$OUT"

python3 - "$OUT" <<'PY'
import json, sys
r = json.loads(sys.argv[1])
assert r["width"] == 640 and r["height"] == 360, "wrong picture size"
assert r["frames"] >= 60, "too few frames: %d" % r["frames"]
assert r["stamped"] >= 0.98 * r["frames"], "timestamps unreadable: %d of %d" % (r["stamped"], r["frames"])
assert 0.0 < r["p50"] < 1000.0, "implausible latency: %s" % r["p50"]
print("ok: %d frames, %d stamped, p50 %.1f ms" % (r["frames"], r["stamped"], r["p50"]))
PY
