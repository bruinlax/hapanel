#!/usr/bin/env bash
# components/ holds unchanged copies of released libraries, so that this repository builds alone. They are never edited
# here: a fix is made in their own repository, released with a tag, and copied again.
#
#   tools/kit.sh check                 are the copies as released? (components/KIT; tools/build.sh asks this too)
#   tools/kit.sh check KIT_REPO        the same, and compared with the tag in the libraries' repository
#   tools/kit.sh update KIT_REPO TAG   replace the copies with those of TAG
#
# Copied: each library without its test/ and examples/. The checksum is over every file's path and content.
set -euo pipefail
self="$(realpath "${BASH_SOURCE[0]}")"
cd "$(dirname "$self")/../components"
libraries=(microlink tailnet)
checksum() { (cd "$1" && find "${libraries[@]}" -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -d' ' -f1); }
field() { sed -n "s/^$1 //p" KIT; }
release() {   # release KIT_REPO TAG DIR
  git -C "$1" archive "refs/tags/$2" "${libraries[@]/#/components/}" | tar -x --strip-components=1 -C "$3"
  for l in "${libraries[@]}"; do rm -rf "$3/$l/test" "$3/$l/examples"; done
}
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
case "${1:-}" in
check)
  [[ "$(checksum .)" == "$(field sha256)" ]] || { echo "components/ differs from release $(field tag): it must not be edited here (tools/kit.sh)" >&2; exit 1; }
  if [[ -n "${2:-}" ]]; then
    release "$2" "$(field tag)" "$tmp"
    for l in "${libraries[@]}"; do diff -r "$tmp/$l" "$l"; done
    [[ "$(git -C "$2" rev-parse "refs/tags/$(field tag)^{commit}")" == "$(field commit)" ]] || { echo "the tag has moved" >&2; exit 1; }
  fi
  echo "components/ is release $(field tag)" ;;
update)
  kit="${2:?KIT_REPO}"; tag="${3:?TAG}"
  release "$kit" "$tag" "$tmp"
  rm -rf "${libraries[@]}"
  for l in "${libraries[@]}"; do cp -r "$tmp/$l" .; done
  printf '# Which release components/ was copied from (tools/kit.sh).\ntag %s\ncommit %s\nsha256 %s\n' \
    "$tag" "$(git -C "$kit" rev-parse "refs/tags/$tag^{commit}")" "$(checksum .)" > KIT
  cat KIT ;;
*) sed -n '2,10s/^# \{0,1\}//p' "$self" >&2; exit 2 ;;
esac
