#!/usr/bin/env bash
# Builds the full source tarball of an agentic-openscad release:
#   OUTDIR/agentic-openscad-VERSION-src.tar.gz
# with every tracked file of the checkout and of its submodules (which
# GitHub's automatic "Source code" archives leave out) under one top folder
# agentic-openscad-VERSION/, plus VERSION.txt and COMMIT.txt so a build from
# the tarball reports the release version without git.
#
# Usage: scripts/agentic/release-source.sh VERSION OUTDIR
# Run it from a clean checkout of the release commit with submodules
# initialized (git submodule update --init --recursive). The tarball is
# reproducible: file order, owners and timestamps come from the commit.
set -euo pipefail

if [ $# -ne 2 ]; then
  echo "usage: $0 VERSION OUTDIR" >&2
  exit 2
fi
VERSION="$1"
OUTDIR="$2"
NAME="agentic-openscad-${VERSION}"

cd "$(git rev-parse --show-toplevel)"

# Files are read from the working tree, so it must match the commit exactly.
if ! git diff --quiet HEAD --; then
  echo "error: tracked files differ from HEAD; release from a clean checkout" >&2
  exit 1
fi
SUBMODULES_OFF="$(git submodule status --recursive | grep '^[^ ]' || true)"
if [ -n "$SUBMODULES_OFF" ]; then
  echo "error: submodules are missing or not at the recorded commits:" >&2
  echo "$SUBMODULES_OFF" >&2
  exit 1
fi

COMMIT="$(git rev-parse --short=9 HEAD)"
MTIME="$(git log -1 --format=%cI HEAD)"
mkdir -p "$OUTDIR"
OUTDIR="$(cd "$OUTDIR" && pwd)"
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

printf '%s\n' "$VERSION" > "$STAGE/VERSION.txt"
printf '%s\n' "$COMMIT" > "$STAGE/COMMIT.txt"

# Tracked files (symlinks kept as links), then the two generated files.
git ls-files -z --recurse-submodules > "$STAGE/files"
# Permissions are normalized (u+rw, go=r plus x where git marks the file
# executable) so the tarball does not depend on the umask of the checkout.
TAR_FLAGS=(--sort=name --mtime="$MTIME" --owner=0 --group=0 --numeric-owner "--mode=u+rw,go=rX" --no-recursion)
tar -cf "$STAGE/src.tar" "${TAR_FLAGS[@]}" --transform "s,^,${NAME}/," --null -T "$STAGE/files"
tar -rf "$STAGE/src.tar" "${TAR_FLAGS[@]}" -C "$STAGE" --transform "s,^,${NAME}/," VERSION.txt COMMIT.txt
gzip -n -9 < "$STAGE/src.tar" > "$OUTDIR/${NAME}-src.tar.gz"

echo "$OUTDIR/${NAME}-src.tar.gz ($(git ls-files --recurse-submodules | wc -l) tracked files, commit $COMMIT)"
