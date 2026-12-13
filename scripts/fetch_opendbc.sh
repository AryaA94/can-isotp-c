#!/usr/bin/env bash
# Download the public comma.ai "opendbc" DBC files (MIT licensed) at one pinned commit and verify
# every file against the SHA-256 manifest scripts/opendbc.sha256. Nothing is committed to this repo:
# the files go to data/opendbc/ (git-ignored).
#
# usage: scripts/fetch_opendbc.sh [dest-dir]      (default: data/opendbc)
set -euo pipefail

COMMIT=3846073c45e548167ffb62d1a85b8f4932c5966a
BASE="https://raw.githubusercontent.com/commaai/opendbc/$COMMIT"
here="$(cd "$(dirname "$0")" && pwd)"
dest="${1:-$here/../data/opendbc}"
manifest="$here/opendbc.sha256"
mkdir -p "$dest"
dest="$(cd "$dest" && pwd)"

n=0
while read -r sum path; do
  out="$dest/$path"
  mkdir -p "$(dirname "$out")"
  if [ -f "$out" ] && echo "$sum  $out" | sha256sum -c --status 2>/dev/null; then
    n=$((n + 1))
    continue                                  # already downloaded and correct
  fi
  curl -fsS --retry 3 -o "$out" "$BASE/$path"
  if ! echo "$sum  $out" | sha256sum -c --status; then
    echo "checksum mismatch: $path" >&2
    rm -f "$out"
    exit 1
  fi
  n=$((n + 1))
done < "$manifest"
echo "opendbc @ ${COMMIT:0:8}: $n files verified in $dest"
