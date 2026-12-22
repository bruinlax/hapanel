#!/usr/bin/env bash
# The Dashboard and the assistants' screens as a silent video, from the firmware's own drawing code (preview.c).
#   test/preview/run.sh OUT.mp4 SCRIPT      e.g. "0:connect,20000:message,24000:dismiss,26000:end"
# HAPANEL_FACES_DIR: your own faces over faces/. HAPANEL_BUILD_DIR: a finished build (LVGL, cJSON). Needs ffmpeg.
set -euo pipefail
out="$(realpath -m "$1")"; script="$2"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
build="${HAPANEL_BUILD_DIR:-/tmp/hapanel-build}"; work="$build/preview"; mods="$build/managed_components"
idf="espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c"
mkdir -p "$work" "$(dirname "$out")"
labels=(); for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done   # as test/emulator/emulate.sh
python3 "$repo/tools/pack_faces.py" "$work/faces.bin" "$repo/faces" ${HAPANEL_FACES_DIR:+"$HAPANEL_FACES_DIR"} >&2
docker run --rm "${labels[@]}" --network none --user "$(id -u):$(id -g)" -v "$repo:/repo:ro" -v "$mods:/mods:ro" -v "$work:/work" -w /work --entrypoint sh "$idf" -ec '
  cp /repo/test/preview/lv_conf.h .
  F="-std=gnu17 -O2 -DLV_CONF_INCLUDE_SIMPLE -I/work -I/mods/lvgl__lvgl"
  if [ ! -f liblvgl.a ]; then
    mkdir -p o; find /mods/lvgl__lvgl/src -name "*.c" | xargs -P 8 -I{} sh -c "gcc $F -w -c {} -o o/\$(echo {} | tr / _).o"; ar rcs liblvgl.a o/*.o; rm -r o
  fi
  ld -r -b binary -o faces.o faces.bin
  M=/repo/main
  gcc $F -Wall -Wno-format-truncation -Wno-cpp -Wno-deprecated-declarations -Wno-unused-function -DLV_LVGL_H_INCLUDE_SIMPLE -I/repo/test/preview/stubs -I$M -I/repo/components/tailnet/include -I/mods/espressif__cjson/cJSON /repo/test/preview/preview.c \
    $M/dashboard_app.c $M/agent_ui.c $M/agent_choose_ui.c $M/statusbar.c $M/mascot.c $M/mascot_view.c $M/routine.c $M/dash_model.c $M/json_depth.c \
    $M/fonts/*.c /mods/espressif__cjson/cJSON/cJSON.c faces.o liblvgl.a -lm -o preview' >&2
docker run --rm "${labels[@]}" --network none --user "$(id -u):$(id -g)" -v "$work:/work:ro" --entrypoint /work/preview "$idf" "$script" 2>"$work/log" \
  | ffmpeg -v error -y -f rawvideo -pix_fmt rgb565le -s 1024x600 -r 25 -i - -an -c:v libx264 -crf 16 -pix_fmt yuv420p "$out" || { cat "$work/log" >&2; exit 1; }
grep faces "$work/log" >&2
