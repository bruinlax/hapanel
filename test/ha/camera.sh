#!/usr/bin/env bash
# A throwaway Home Assistant with one moving camera, for the live view (docs/CAMERA.md). In memory, on a network of its
# own, under its own names, so it can run next to test/ha/start.sh.
#   test/ha/camera.sh STATE.json      start and set up; then test/emulator/emulate.sh camera OUT STATE.json with
#                                     HAPANEL_HA_CONTAINER=hapanel-cam-ha
#   test/ha/camera.sh stop
# The camera is go2rtc (Home Assistant's own image has it) with a moving test picture, H.264 over RTSP: camera.yard is
# that camera as an ordinary stream camera; camera.yard_panel is the same as MJPEG, the way docs/CAMERA.md sets it up.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ha=hapanel-cam-ha; rtc=hapanel-cam-go2rtc; net=hapanel-cam-net; port="${HAPANEL_CAM_PORT:-18323}"
image=ghcr.io/home-assistant/home-assistant:stable
if [[ "${1:?STATE.json or stop}" == stop ]]; then
  docker rm -f "$ha" "$rtc" >/dev/null 2>&1 || true
  docker network rm "$net" >/dev/null 2>&1 || true
  exit 0
fi
labels=()
for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done
docker network inspect "$net" >/dev/null 2>&1 || docker network create "${labels[@]}" "$net" >/dev/null
docker run -d --rm --name "$rtc" --network "$net" "${labels[@]}" -v "$here/go2rtc.yaml:/g.yaml:ro" --entrypoint go2rtc \
  "$image" -config /g.yaml >/dev/null
docker run -d --rm --name "$ha" --network "$net" "${labels[@]}" --tmpfs /config:rw,exec -p "127.0.0.1:$port:8123" \
  -v "$here/camera.yaml:/camera.yaml:ro" --entrypoint sh "$image" -c "cp /camera.yaml /config/configuration.yaml; exec /init" >/dev/null
uv run --isolated --no-project --with websockets python "$here/camera.py" --ha "http://127.0.0.1:$port" --state "$1"
