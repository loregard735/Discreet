#!/usr/bin/env bash
# Snapshot of the read routes: status, content type, extra headers and, for JSON,
# the sorted key list. Values are left out, they change from one call to the next.
#   routes.sh <ip>          writes tools/comm-test/routes-<ip>.txt
#   routes.sh <ip> --diff   compares a fresh snapshot with that file
set -euo pipefail

ip=${1:?usage: routes.sh <ip> [--diff]}
mode=${2:-}
here=$(cd "$(dirname "$0")" && pwd)
ref="$here/routes-$ip.txt"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

routes=(/getValues /getConfig /profiles /getCurrentTheme /listFiles /logData /shots/index.csv /)

snapshot() {
  for r in "${routes[@]}"; do
    rm -f "$tmp/h" "$tmp/b"
    status=$(curl -s --max-time 10 -D "$tmp/h" -o "$tmp/b" -w '%{http_code}' "http://$ip$r" || true)
    type=$(grep -is '^content-type:' "$tmp/h" | head -1 | cut -d: -f2- | tr -d ' \r' || true)
    extra=$(grep -isoE '^(access-control-[a-z-]+|cache-control|x-log-[a-z]+):' "$tmp/h" | tr -d ':' | tr 'A-Z' 'a-z' | sort | paste -sd, - || true)
    echo "$r status=$status type=$type headers=${extra:-none}"
    if [[ $type == application/json* ]]; then
      python3 - "$tmp/b" <<'EOF'
import json, sys
try:
    d = json.load(open(sys.argv[1]))
except Exception as e:
    print("  invalid json:", type(e).__name__)
    sys.exit()
if isinstance(d, dict):
    print("  keys:", ",".join(sorted(d)))
elif isinstance(d, list):
    keys = sorted({k for x in d if isinstance(x, dict) for k in x})
    print("  array of:", ",".join(keys) or "scalars")
else:
    print("  scalar:", type(d).__name__)
EOF
    fi
  done
}

if [[ $mode == --diff ]]; then
  [[ -f $ref ]] || { echo "no reference $ref; run without --diff first" >&2; exit 2; }
  snapshot > "$tmp/now.txt"
  diff -u "$ref" "$tmp/now.txt" && echo "no differences"
else
  snapshot > "$ref"
  cat "$ref"
fi
