#!/usr/bin/env bash
# Build hapanel in Espressif's ESP-IDF container and sign the result.
#
#   tools/build.sh 0.1.0                 release image
#   HAPANEL_TEST_NOCONFIRM=ON tools/build.sh 0.1.1   rollback probe (never confirms itself; for testing the way back)
#   HAPANEL_SD_CARD=ON tools/build.sh 0.1.1          with the memory card slot (docs/PHOTOS.md: not proven on a board yet)
#
# Environment:
#   HAPANEL_SIGNING_KEY      ECDSA P-256 private key (PEM) that signs updates; its public key is built into the
#                            image, which then accepts only images signed with it. Default
#                            ~/.config/hapanel/signing-key.pem. Make one with:
#                              openssl ecparam -name prime256v1 -genkey -noout -out ~/.config/hapanel/signing-key.pem
#   HAPANEL_UPDATE_PUBKEY    build without the private key: the public key as 130 hex digits. The image then takes the same
#                            updates, but there is no -signed.bin: it can only be installed over a cable.
#   HAPANEL_SDKCONFIG_EXTRA  an extra sdkconfig fragment (e.g. CONFIG_HAPANEL_IMPORT_NVS_NAMESPACE="...") kept
#                            outside the repository
#   HAPANEL_FACES_DIR        a folder of *.json for the mascot, over faces/ (tools/pack_faces.py), outside the repository
#   HAPANEL_BUILD_DIR        scratch directory on local disk (default /tmp/hapanel-build)
#   HAPANEL_DOCKER_ARGS      more options for the build container (for example --cpuset-cpus=0-5 on a shared machine)
#   HAPANEL_COMPONENT_SEED   a managed_components directory to copy components from instead of downloading them
#
# Writes dist/hapanel-v<version>[-probe].bin (the app), -signed.bin (the app + signature trailer, what tools/update.py
# sends). For a release also -factory.bin, the same firmware without the wake word and without your own faces, small enough
# for the 3 MB factory slot, and -flash.bin, a whole flash for a blank board or the emulator: bootloader, partition table,
# -factory.bin in the factory slot and the app in the first update slot, which starts.
set -euo pipefail
version="${1:?usage: tools/build.sh X.Y.Z}"
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[a-z0-9]+)?$ ]] || { echo "version must be X.Y.Z or X.Y.Z-name" >&2; exit 2; }
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${HAPANEL_BUILD_DIR:-/tmp/hapanel-build}"
probe="${HAPANEL_TEST_NOCONFIRM:-OFF}"
sd="${HAPANEL_SD_CARD:-OFF}"
key="${HAPANEL_SIGNING_KEY:-$HOME/.config/hapanel/signing-key.pem}"
tag="$version"; [[ "$probe" == ON ]] && tag="$version-probe"
idf="espressif/idf@sha256:81893c71bb5e570088901f21def8684c25cd2a9020281bd01b843a7655edb18c"   # ESP-IDF v6.1
pubkey="${HAPANEL_UPDATE_PUBKEY:-}"
[[ -n "$pubkey" || -r "$key" ]] || { echo "no signing key at $key (see the header of this script)" >&2; exit 1; }
[[ -n "$pubkey" ]] || pubkey="$(openssl ec -in "$key" -pubout -outform DER 2>/dev/null | tail -c 65 | od -An -tx1 | tr -d ' \n')"
[[ ${#pubkey} == 130 && $pubkey == 04* ]] || { echo "signing key is not an EC P-256 key" >&2; exit 1; }

"$repo/tools/kit.sh" check   # components/ is as released, not edited

# Sources are copied to local disk: building on a network share is slow. Compared by content and stamped with the time of
# the copy (no -t): with the files' own times, building another branch here would keep the first one's object files.
mkdir -p "$build/src" "$build/out" "$repo/dist"
rsync -rlpD --checksum --delete --exclude build --exclude dist --exclude managed_components --exclude .git --exclude 'sdkconfig' --exclude own-faces \
  --exclude 'sdkconfig.old' "$repo/" "$build/src/"
if [[ -n "${HAPANEL_COMPONENT_SEED:-}" && ! -d "$build/src/managed_components" ]]; then
  mkdir -p "$build/src/managed_components"
  for c in "$HAPANEL_COMPONENT_SEED"/*; do cp -a "$c" "$build/src/managed_components/"; done
fi
[[ -d "$build/managed_components" ]] && { rm -rf "$build/src/managed_components"; cp -a "$build/managed_components" "$build/src/"; }
defaults="/src/components/tailnet/sdkconfig.tailnet;/src/sdkconfig.defaults"
if [[ -n "${HAPANEL_SDKCONFIG_EXTRA:-}" ]]; then
  cp "$HAPANEL_SDKCONFIG_EXTRA" "$build/src/sdkconfig.extra"; defaults="$defaults;/src/sdkconfig.extra"
fi
rm -rf "$build/src/own-faces"
if [[ -n "${HAPANEL_FACES_DIR:-}" ]]; then mkdir "$build/src/own-faces"; cp "$HAPANEL_FACES_DIR"/*.json "$build/src/own-faces/"; fi

compile() {   # compile OUT SLIM OWN_FACES; each keeps its own object files
  mkdir -p "$build/$1"
  rm -f "$build/$1/sdkconfig"   # always start from the defaults
  docker run --rm ${HAPANEL_DOCKER_ARGS:-} --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$build:/work" -v "$build/src:/src" -w /src "$idf" \
    idf.py -B "/work/$1" -D "SDKCONFIG=/work/$1/sdkconfig" -D "SDKCONFIG_DEFAULTS=$defaults" \
      -D "HAPANEL_VERSION=$version" -D "HAPANEL_SLIM=$2" -D "HAPANEL_OWN_FACES=$3" -D "HAPANEL_UPDATE_PUBKEY=$pubkey" -D "HAPANEL_TEST_NOCONFIRM=$probe" -D "HAPANEL_SD_CARD=$sd" build
}
compile out OFF "$([[ -d "$build/src/own-faces" ]] && echo ON || echo OFF)"
[[ "$probe" == ON ]] || compile out-factory ON OFF
# Keep the downloaded components for the next build, and the lock file in the repository.
rm -rf "$build/managed_components"; cp -a "$build/src/managed_components" "$build/"
cp "$build/src/dependencies.lock" "$repo/dependencies.lock"

app="$repo/dist/hapanel-v$tag.bin"
cp "$build/out/hapanel.bin" "$app"
# Signed file: app, DER signature (SHA-256 / ECDSA P-256) zero-padded to 72 bytes, its length (1 byte), "HAPSIG1".
[[ -n "${HAPANEL_UPDATE_PUBKEY:-}" ]] || python3 - "$app" "${app%.bin}-signed.bin" "$key" <<'PY'
import subprocess, sys
from pathlib import Path
app, out, key = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
sig = subprocess.check_output(["openssl", "dgst", "-sha256", "-sign", key, str(app)])
assert 8 <= len(sig) <= 72
out.write_bytes(app.read_bytes() + sig + bytes(72 - len(sig)) + bytes([len(sig)]) + b"HAPSIG1")
PY
size=$(stat -c %s "$app")
if (( size > 0x600000 )); then echo "image $app is $size bytes, larger than a 6 MB update slot" >&2; exit 1; fi
if [[ "$probe" != ON ]]; then
  factory="${app%.bin}-factory.bin"
  cp "$build/out-factory/hapanel.bin" "$factory"
  small=$(stat -c %s "$factory")
  if (( small > 0x300000 )); then echo "image $factory is $small bytes, larger than the 3 MB factory slot" >&2; exit 1; fi
  cp "$build/out/bootloader/bootloader.bin" "$repo/dist/bootloader-v$tag.bin"
  cp "$build/out/partition_table/partition-table.bin" "$repo/dist/partitions-v$tag.bin"
  # The slot to start is ota_0, confirmed: the full image. The factory image is what is left when both slots fail.
  python3 "$repo/tools/cable_slot.py" --first "$build/out/otadata-first.bin"
  docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$build:/work" -v "$repo/dist:/dist" "$idf" \
    python -m esptool --chip esp32p4 merge-bin -o "/dist/hapanel-v$tag-flash.bin" --flash-mode dio --flash-freq 80m \
    --flash-size 16MB 0x2000 /work/out/bootloader/bootloader.bin 0x10000 /work/out/partition_table/partition-table.bin \
    0x18000 /work/out/otadata-first.bin 0x20000 /work/out-factory/hapanel.bin 0x320000 /work/out/hapanel.bin >/dev/null
  echo "image $factory: $small bytes, $(( 0x300000 - small )) bytes free in the 3 MB factory slot"
fi
echo "image $app: $size bytes, $(( 0x600000 - size )) bytes free in a 6 MB update slot"
sha256sum "$app"
[[ -n "${HAPANEL_UPDATE_PUBKEY:-}" ]] || sha256sum "${app%.bin}-signed.bin"
