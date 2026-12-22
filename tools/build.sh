#!/usr/bin/env bash
# Build hapanel in Espressif's ESP-IDF container and sign the result.
#
#   tools/build.sh 0.1.0                 release image
#   HAPANEL_TEST_NOCONFIRM=ON tools/build.sh 0.1.1   rollback probe (never confirms itself; for testing the way back)
#
# Environment:
#   HAPANEL_SIGNING_KEY      ECDSA P-256 private key (PEM) that signs updates; its public key is built into the
#                            image, which then accepts only images signed with it. Default
#                            ~/.config/hapanel/signing-key.pem. Make one with:
#                              openssl ecparam -name prime256v1 -genkey -noout -out ~/.config/hapanel/signing-key.pem
#   HAPANEL_SDKCONFIG_EXTRA  an extra sdkconfig fragment (e.g. CONFIG_HAPANEL_IMPORT_NVS_NAMESPACE="...") kept
#                            outside the repository
#   HAPANEL_BUILD_DIR        scratch directory on local disk (default /tmp/hapanel-build)
#   HAPANEL_COMPONENT_SEED   a managed_components directory to copy components from instead of downloading them
#
# Writes dist/hapanel-v<version>[-probe].bin (the app), -signed.bin (the app + signature trailer, what tools/update.py
# sends), and for a release a bench image -flash.bin (bootloader, partition table and the app in the factory slot,
# for an emulator or a blank board).
set -euo pipefail
version="${1:?usage: tools/build.sh X.Y.Z}"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "version must be X.Y.Z" >&2; exit 2; }
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${HAPANEL_BUILD_DIR:-/tmp/hapanel-build}"
probe="${HAPANEL_TEST_NOCONFIRM:-OFF}"
key="${HAPANEL_SIGNING_KEY:-$HOME/.config/hapanel/signing-key.pem}"
tag="$version"; [[ "$probe" == ON ]] && tag="$version-probe"
idf="espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c"   # ESP-IDF v6.1
[[ -r "$key" ]] || { echo "no signing key at $key (see the header of this script)" >&2; exit 1; }
pubkey="$(openssl ec -in "$key" -pubout -outform DER 2>/dev/null | tail -c 65 | od -An -tx1 | tr -d ' \n')"
[[ ${#pubkey} == 130 && $pubkey == 04* ]] || { echo "signing key is not an EC P-256 key" >&2; exit 1; }

# Sources are copied to local disk: building on a network share is slow.
mkdir -p "$build/src" "$build/out" "$repo/dist"
rsync -a --delete --exclude build --exclude dist --exclude managed_components --exclude .git --exclude 'sdkconfig' \
  --exclude 'sdkconfig.old' "$repo/" "$build/src/"
if [[ -n "${HAPANEL_COMPONENT_SEED:-}" && ! -d "$build/src/managed_components" ]]; then
  mkdir -p "$build/src/managed_components"
  for c in "$HAPANEL_COMPONENT_SEED"/*; do cp -a "$c" "$build/src/managed_components/"; done
fi
[[ -d "$build/managed_components" ]] && { rm -rf "$build/src/managed_components"; cp -a "$build/managed_components" "$build/src/"; }
defaults="/src/sdkconfig.defaults"
if [[ -n "${HAPANEL_SDKCONFIG_EXTRA:-}" ]]; then
  cp "$HAPANEL_SDKCONFIG_EXTRA" "$build/src/sdkconfig.extra"; defaults="$defaults;/src/sdkconfig.extra"
fi
rm -f "$build/out/sdkconfig"   # always start from the defaults
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$build:/work" -v "$build/src:/src" -w /src "$idf" \
  idf.py -B /work/out -D SDKCONFIG=/work/out/sdkconfig -D "SDKCONFIG_DEFAULTS=$defaults" \
    -D "HAPANEL_VERSION=$version" -D "HAPANEL_UPDATE_PUBKEY=$pubkey" -D "HAPANEL_TEST_NOCONFIRM=$probe" build
# Keep the downloaded components for the next build, and the lock file in the repository.
rm -rf "$build/managed_components"; cp -a "$build/src/managed_components" "$build/"
cp "$build/src/dependencies.lock" "$repo/dependencies.lock"

app="$repo/dist/hapanel-v$tag.bin"
cp "$build/out/hapanel.bin" "$app"
# Signed file: app, DER signature (SHA-256 / ECDSA P-256) zero-padded to 72 bytes, its length (1 byte), "HAPSIG1".
python3 - "$app" "${app%.bin}-signed.bin" "$key" <<'PY'
import subprocess, sys
from pathlib import Path
app, out, key = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
sig = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", key, str(app)])
assert 8 <= len(sig) <= 72
out.write_bytes(app.read_bytes() + sig + bytes(72 - len(sig)) + bytes([len(sig)]) + b"HAPSIG1")
PY
if [[ "$probe" != ON ]]; then
  cp "$build/out/bootloader/bootloader.bin" "$repo/dist/bootloader-v$tag.bin"
  cp "$build/out/partition_table/partition-table.bin" "$repo/dist/partitions-v$tag.bin"
  docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$build:/work" -v "$repo/dist:/dist" "$idf" \
    python -m esptool --chip esp32p4 merge-bin -o "/dist/hapanel-v$tag-flash.bin" --flash-mode dio --flash-freq 80m \
    --flash-size 16MB 0x2000 /work/out/bootloader/bootloader.bin 0x10000 /work/out/partition_table/partition-table.bin \
    0x18000 /work/out/ota_data_initial.bin 0x20000 /work/out/hapanel.bin >/dev/null
fi
size=$(stat -c %s "$app")
# Every release must still fit the 3 MB factory slot: a blank board, the bench image and the emulator start from it.
if (( size > 0x300000 )); then
  echo "image $app is $size bytes, larger than the 3 MB factory slot ($(( 0x300000 )) bytes): make it smaller" >&2
  exit 1
fi
echo "image $app: $size bytes, $(( 0x600000 - size )) bytes free in a 6 MB update slot, $(( 0x300000 - size )) in the 3 MB factory slot"
sha256sum "$app" "${app%.bin}-signed.bin"
