#!/usr/bin/env bash
# Compile and run the host unit tests in a throwaway gcc container. cJSON comes from the build's managed component.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cjson="${HAPANEL_CJSON_DIR:-${HAPANEL_BUILD_DIR:-/tmp/hapanel-build}/managed_components/espressif__cjson/cJSON}"
[[ -f "$cjson/cJSON.c" ]] || { echo "cJSON not found at $cjson (run tools/build.sh once, or set HAPANEL_CJSON_DIR)" >&2; exit 1; }
docker run --rm --user "$(id -u):$(id -g)" --network none -v "$repo:/repo:ro" -v "$cjson:/cjson:ro" \
  espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c \
  sh -c 'python3 /repo/tools/pack_faces.py /tmp/faces.bin /repo/faces > /dev/null && gcc -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I/repo/main -I/cjson -I/repo/test/host/stubs \
           /repo/test/host/test_main.c /repo/test/host/test_dash.c /repo/test/host/test_safety.c /repo/test/host/test_agent.c /repo/test/host/test_look.c /repo/test/host/test_photos.c /repo/main/photo_rules.c /repo/main/photo_flash.c /repo/test/host/test_wear.c /repo/main/routine.c /repo/main/mascot.c /repo/main/look_rules.c /repo/main/camera_ae.c /repo/main/agent_req.c /repo/main/timezone.c /repo/test/host/test_lvmem.c /repo/test/host/test_audio.c /repo/main/decim.c /repo/main/mp3_stream.c /repo/main/lv_mem_psram.c /repo/main/dash_model.c /repo/main/camera_src.c /repo/main/ha_ws_table.c /repo/main/json_depth.c /repo/main/timesub.c /repo/main/web_auth.c /repo/main/oauth.c /repo/main/ha_msg.c /repo/main/wav.c /repo/main/wifilist.c /repo/main/vad.c /repo/main/ai_msg.c /cjson/cJSON.c -lm -o /tmp/t && /tmp/t'
