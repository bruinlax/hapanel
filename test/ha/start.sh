#!/usr/bin/env bash
# Start a throwaway Home Assistant with Wyoming Whisper (speech to text) and Piper (text to speech), all in memory
# (tmpfs), on a private Docker network. Home Assistant is published on 127.0.0.1:18123 only.
#   test/ha/start.sh          start, then: uv run --isolated --with websockets python test/ha/setup.py --state STATE
#   test/ha/start.sh stop     remove the containers and the network
# Whisper and Piper download their models on first start (internet access is needed for that).
set -euo pipefail
if [[ "${1:-}" == stop ]]; then
  docker rm -f hapanel-ha hapanel-whisper hapanel-piper >/dev/null 2>&1 || true
  docker network rm hapanel-test >/dev/null 2>&1 || true
  exit 0
fi
# Optional labels for the containers, for hosts that track who started what: HAPANEL_DOCKER_LABELS="a=1 b=2".
labels=()
for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done
docker network inspect hapanel-test >/dev/null 2>&1 || docker network create "${labels[@]}" hapanel-test >/dev/null
docker run -d --rm --name hapanel-whisper --network hapanel-test "${labels[@]}" --tmpfs /data \
  rhasspy/wyoming-whisper:latest --model tiny-int8 --language en >/dev/null
docker run -d --rm --name hapanel-piper --network hapanel-test "${labels[@]}" --tmpfs /data \
  rhasspy/wyoming-piper:latest --voice en_US-lessac-medium >/dev/null
docker run -d --rm --name hapanel-ha --network hapanel-test "${labels[@]}" --tmpfs /config:rw,exec \
  -p 127.0.0.1:18123:8123 ghcr.io/home-assistant/home-assistant:stable >/dev/null
echo "Home Assistant starting on http://127.0.0.1:18123"
