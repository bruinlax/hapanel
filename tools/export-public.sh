#!/usr/bin/env bash
# Make the tree for the public repository: one fresh commit of what HEAD (or a given ref) holds, without this
# repository's history (early commits carry test-only labels and wording that do not belong in public).
# Publishes nothing: it writes a new local git repository and checks it. Pushing it is a separate, human step.
#
#   tools/export-public.sh OUT_DIR [REF]
set -euo pipefail
out="${1:?usage: tools/export-public.sh OUT_DIR [REF]}"
ref="${2:-HEAD}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[[ ! -e "$out" ]] || { echo "$out exists: give a new directory" >&2; exit 1; }
mkdir -p "$out"
# Never exported, even if they get committed: local-only test settings (an insecure tailnet configuration).
exclude=(test/tailnet/insecure.sdkconfig)
git -C "$repo" archive "$ref" | tar -x -C "$out"
for f in "${exclude[@]}"; do rm -f "$out/$f"; done
# Words that must not be in the public tree (session labels from test tooling, the original owner's set-up).
# (Spelled in pieces so this file does not match itself.)
words="BOTSVC""_SESSION|svc""\\.owner|svc""\\.expires|house""hold"
if grep -rInE "$words" "$out" --exclude-dir=.git; then
  echo "export refused: the lines above must not be published" >&2
  rm -rf "$out"; exit 1
fi
version="$(git -C "$repo" describe --tags --always "$ref" 2>/dev/null || git -C "$repo" rev-parse --short "$ref")"
git -C "$out" init -q -b main
git -C "$out" add -A
git -C "$out" -c user.name=hapanel -c user.email=hapanel@users.noreply.invalid commit -q -m "hapanel ($version)"
echo "public tree in $out: $(git -C "$out" ls-files | wc -l) files, one commit. Nothing was pushed."
