#!/usr/bin/env bash
# Host tests for ha_mqtt.c in a throwaway gcc container (same image and flags as run.sh), then the Python package's
# tests, which check the messages the C code built against spec/ha-mqtt.json.
#   test/host/run_ha_mqtt.sh            C tests + spec header check + Python tests
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cjson="${HAPANEL_CJSON_DIR:-${HAPANEL_BUILD_DIR:-/tmp/hapanel-build}/managed_components/espressif__cjson/cJSON}"
[[ -f "$cjson/cJSON.c" ]] || { echo "cJSON not found at $cjson (run tools/build.sh once, or set HAPANEL_CJSON_DIR)" >&2; exit 1; }
python3 "$repo/tools/gen_ha_mqtt.py" --check
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
docker run --rm --user "$(id -u):$(id -g)" --network none -v "$repo:/repo:ro" -v "$cjson:/cjson:ro" -v "$out:/out" \
  espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c \
  sh -c 'gcc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I/repo/main -I/cjson \
           /repo/test/host/test_ha_mqtt.c /repo/main/ha_mqtt.c /cjson/cJSON.c -lm -o /tmp/t && /tmp/t /out'
PYTHONDONTWRITEBYTECODE=1 HAPANEL_MESSAGES="$out" uv run --isolated --project "$repo/server" --extra test pytest -q -p no:cacheprovider "$repo/server/tests"
