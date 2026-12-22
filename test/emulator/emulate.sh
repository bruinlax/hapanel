#!/usr/bin/env bash
# Run a scenario of test/emulator/run.py in the hapanel-emu image (built from test/emulator/Dockerfile).
#
#   test/emulator/emulate.sh boot   OUT_DIR
#   test/emulator/emulate.sh update OUT_DIR
#   test/emulator/emulate.sh agent  OUT_DIR                           (an LLM's messages and requests to listen)
#   test/emulator/emulate.sh panel  OUT_DIR HA_STATE.json             (needs test/ha/start.sh running)
#   test/emulator/emulate.sh openai OUT_DIR HA_STATE.json MIC.wav     (a fake OpenAI service runs inside the container)
#   test/emulator/emulate.sh voice  OUT_DIR HA_STATE.json MIC.wav     (needs test/ha/start.sh running)
#   test/emulator/emulate.sh dash   OUT_DIR HA_STATE.json             (and test/ha/dashboard.py run once)
#   test/emulator/emulate.sh tailnet OUT_DIR HA_STATE.json MIC.wav TAILNET_DIR  (test/tailnet/start.sh TAILNET_DIR
#                                                                       running; image built with
#                                                                       test/tailnet/insecure.sdkconfig)
#   test/emulator/emulate.sh browser OUT_DIR HA_STATE.json            (real Chromium, WebKit and Firefox on the setup
#                                                                       page: test/emulator/browser_check.py in
#                                                                       Playwright's image, test/emulator/browsers.Dockerfile)
#   test/emulator/emulate.sh migrate OUT_DIR HA_STATE.json            (HAPANEL_EMU_VERSION=OLD, HAPANEL_EMU_SEQUENCE=
#                                                                       OLD-signed,NEW-signed: across a protocol change)
#
# Uses dist/hapanel-v<version>-flash.bin (HAPANEL_EMU_VERSION, default the newest) and, for update, the signed
# images named in HAPANEL_EMU_SEQUENCE (default A,B,PROBE = the three newest -signed.bin files). The container shares
# the test Home Assistant's network namespace (hapanel-ha), so the emulated board reaches it at http://10.0.2.1:8123;
# without it the container has no network at all.
set -euo pipefail
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
scenario="${1:?scenario}"; out="$(mkdir -p "${2:?out dir}" && cd "$2" && pwd)"
version="${HAPANEL_EMU_VERSION:-$(ls "$repo"/dist/hapanel-v*-flash.bin | sed -E 's/.*-v([0-9.]+)-flash.bin/\1/' | sort -V | tail -1)}"
seq="${HAPANEL_EMU_SEQUENCE:-$(cd "$repo/dist" && ls hapanel-v*-signed.bin | sort -V | tail -3 | paste -sd,)}"
net=(--network none)
docker inspect hapanel-ha >/dev/null 2>&1 && net=(--network container:hapanel-ha)
mounts=()
# Optional labels for the containers, for hosts that track who started what: HAPANEL_DOCKER_LABELS="a=1 b=2".
labels=()
for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done
args=(--flash "/dist/hapanel-v$version-flash.bin" --version "$version" --out /out --scenario "$scenario")
# HAPANEL_EMU_FLASH=FILE starts from another whole flash image instead (for example a board's factory dump with the
# release written over it, to prove a cable install); the checks still expect HAPANEL_EMU_VERSION.
flash_mount=()
if [[ -n "${HAPANEL_EMU_FLASH:-}" ]]; then
  flash_mount=(-v "$(realpath "$HAPANEL_EMU_FLASH"):/in/flash.bin:ro"); args[1]=/in/flash.bin
fi
[[ "$scenario" == update || "$scenario" == migrate ]] && args+=(--images /dist --sequence "$seq")
if [[ "$scenario" == browser || "$scenario" == panel || "$scenario" == dash* || "$scenario" == extras || "$scenario" == mqtt || "$scenario" == migrate ]]; then
  mounts=(-v "$(realpath "$3"):/in/ha.json:ro")
  args+=(--ha-state /in/ha.json)
fi
if [[ "$scenario" == voice || "$scenario" == openai ]]; then
  mounts=(-v "$(realpath "$3"):/in/ha.json:ro" -v "$(realpath "$4"):/in/mic.wav:ro")
  args+=(--ha-state /in/ha.json --audio /in/mic.wav)
fi
if [[ "$scenario" == browser ]]; then
  # The browsers run next to the emulated panel (the same network namespace) and wait for run.py to be ready.
  pw_image=hapanel-browsers:dev
  docker image inspect "$pw_image" >/dev/null 2>&1 || docker build -q "${labels[@]}" -t "$pw_image" \
    -f "$repo/test/emulator/browsers.Dockerfile" "$repo/test/emulator" >/dev/null
  docker inspect hapanel-ha >/dev/null 2>&1 || { echo "browser needs test/ha/start.sh running" >&2; exit 1; }
  docker rm -f hapanel-browsers >/dev/null 2>&1 || true
  docker run --rm --name hapanel-browsers "${labels[@]}" --network container:hapanel-ha --shm-size 1g --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$repo/test/emulator/browser_check.py:/t/browser_check.py:ro" -v "$(realpath "$3"):/in/ha.json:ro" \
    "$pw_image" python -I /t/browser_check.py /in/ha.json ${HAPANEL_BROWSERS:-} > "$out/browsers.log" 2>&1 &
  pw_pid=$!
  trap 'kill "$pw_pid" 2>/dev/null; docker rm -f hapanel-browsers >/dev/null 2>&1 || true' EXIT
fi
if [[ "$scenario" == tailnet ]]; then
  mounts=(-v "$(realpath "$3"):/in/ha.json:ro" -v "$(realpath "$4"):/in/mic.wav:ro" -v "$(realpath "$5"):/in/tailnet:ro")
  args+=(--ha-state /in/ha.json --audio /in/mic.wav --tailnet /in/tailnet)
  # The peer's side: once the panel reports its tailnet address, reach it from the throwaway Tailscale client:
  # ping, the page, a form without the code, the console unsigned, and which TCP ports below 1025 (and the console's)
  # are open.
  ( for _ in $(seq 1800); do [[ -s "$out/tailnet-ip.txt" ]] && break; sleep 1; done
    ip="$(cat "$out/tailnet-ip.txt" 2>/dev/null)"; [[ -n "$ip" ]] || exit 0
    docker exec -e IP="$ip" hapanel-tspeer sh -c '
      tailscale ping -c 5 --timeout 10s "$IP" 2>&1 | tail -2
      echo "--- page"; wget -qO- -T 30 "http://$IP/" 2>&1 | head -c 6000; echo
      echo "--- post"; wget -qO- -T 30 --post-data "do=off" "http://$IP/tailnet" 2>&1 | head -c 2000 > /tmp/p
      grep -q "Enter the code shown on the panel\|403\|Forbidden\|refused" /tmp/p && echo POST-REFUSED; head -c 400 /tmp/p; echo
      echo "--- console"; c="$( (sleep 2; echo STATUS; sleep 3) | nc -w 6 "$IP" 3232 2>&1 | head -c 400)"; echo "$c"
      echo "$c" | grep -q "\"type\":\"hapanel\"" || echo CONSOLE-UNSIGNED-REFUSED
      open=""; for p in $(seq 1 1024) 3232 8080 8123 1883; do nc -z -w 2 "$IP" "$p" 2>/dev/null && open="$open $p"; done
      echo "OPEN:$open"' > "$out/peer.tmp" 2>&1
    mv "$out/peer.tmp" "$out/peer.txt" ) &
  peer_pid=$!
  trap 'kill "$peer_pid" 2>/dev/null || true' EXIT
fi
docker run --rm "${labels[@]}" "${net[@]}" -e MQTT_BROKER -e MQTT_PASS -e TAILNET_SECURE -e MQTT_LEAVE_ON --user "$(id -u):$(id -g)" -v "$repo:/repo:ro" -v "$repo/dist:/dist:ro" \
  -v "$out:/out" "${mounts[@]}" "${flash_mount[@]}" hapanel-emu:dev python /repo/test/emulator/run.py "${args[@]}"
if [[ "$scenario" == panel && -s "$out/page.html" ]]; then
  # The page's paste script, in Node against a stub browser: plain http, a refused clipboard, an allowed one.
  docker run --rm "${labels[@]}" --network none --user "$(id -u):$(id -g)" -v "$repo/test/emulator:/t:ro" \
    -v "$out:/out:ro" node:22-alpine node /t/paste_check.js /out/page.html
fi
