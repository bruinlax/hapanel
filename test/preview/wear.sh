#!/usr/bin/env bash
# A contact sheet of something he wears (faces/60-wear.json) on every face, drawn by the firmware's own routine.c.
#   test/preview/wear.sh OUT.png WHAT|none [FACE ...]      no faces: all of them
# HAPANEL_FACES_DIR: your own faces over faces/. N=6: moments of each. BODY=stand|walk|stamp|foot_tap, FACING=-1..1.
# SIZE="190 230 0.9": the picture and its scale, as on a message (the Dashboard: "624 496 1.95"). COLS=12. Needs Docker and uv.
set -euo pipefail
out="$(realpath -m "$1")"; what="$2"; shift 2
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
labels=(); for l in ${HAPANEL_DOCKER_LABELS:-}; do labels+=(--label "$l"); done
python3 "$repo/tools/pack_faces.py" "$work/faces.bin" "$repo/faces" ${HAPANEL_FACES_DIR:+"$HAPANEL_FACES_DIR"} >&2
read -r w h scale <<<"${SIZE:-190 230 0.9}"
docker run --rm "${labels[@]}" --network none --user "$(id -u):$(id -g)" -v "$repo:/repo:ro" -v "$work:/work" --entrypoint sh \
  espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c -c '
  gcc -std=gnu17 -O2 -Wall -Wextra -fsanitize=address,undefined -I/repo/test/host/stubs -I/repo/main /repo/test/preview/wear.c /repo/main/routine.c -lm -o /tmp/wear \
  && /tmp/wear /work/faces.bin "$@" > /work/px 2> /work/names || { cat /work/names >&2; exit 1; }' sh \
  "$what" "$w" "$h" "$scale" "${BODY:-stand}" "${FACING:-0}" "${N:-6}" "${@:-all}"
uv run -q --no-project --isolated --with pillow==11.1.0 --with numpy python - "$work" "$out" "$w" "$h" "${COLS:-12}" <<'PY'
import sys
import numpy as np
from PIL import Image, ImageDraw
work, out, w, h, cols = sys.argv[1], sys.argv[2], *map(int, sys.argv[3:])
px = np.fromfile(f"{work}/px", "<u2").reshape(-1, h, w).astype(int)
rgb = np.stack([(px >> 11) * 255 // 31, (px >> 5 & 63) * 255 // 63, (px & 31) * 255 // 31], -1).astype("uint8")
names = [l.split() for l in open(f"{work}/names")]
sheet = Image.new("RGB", (cols * (w + 4), -(-len(px) // cols) * (h + 18)), "#333")
d = ImageDraw.Draw(sheet)
for i, (p, n) in enumerate(zip(rgb, names)):
    x, y = i % cols * (w + 4), i // cols * (h + 18)
    sheet.paste(Image.fromarray(p), (x, y + 14))
    d.text((x + 2, y + 1), f"{n[0]} {n[1]} ms", "white")
    if (px[i][0] != 0x10a3).any(): d.rectangle((x, y + 14, x + w - 1, y + h + 13), outline="red", width=3); print("reaches the top:", *n[:2])
sheet.save(out)
PY
