#!/usr/bin/env bash
# Is this MicroLink the published 2.3.0 plus the patches, and nothing else?   check.sh camm2325__microlink-v2.3.0.zip
set -euo pipefail
zip="$(realpath "$1")"; patches="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
echo "ef3d19f01fcf866f40038634afaac391b3a0564df2e3cc98b7a23189ba2adbba  $zip" | sha256sum --check --quiet
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
python3 -m zipfile -e "$zip" "$tmp"
cd "$tmp"
for p in "$patches"/*.patch; do GIT_CEILING_DIRECTORIES="$(dirname "$tmp")" git apply --whitespace=nowarn "$p"; done
diff -r --exclude patches "$tmp" "$patches/.." && echo "MicroLink 2.3.0 plus $(ls "$patches"/*.patch | wc -l) patches: ok"
