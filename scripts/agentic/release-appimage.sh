#!/usr/bin/env bash
# Builds the x86_64 AppImage of an agentic-openscad release from its source
# tarball (scripts/agentic/release-source.sh):
#   OUTDIR/agentic-openscad-VERSION-x86_64.AppImage
#
# The build runs in upstream's AppImage image (Ubuntu 22.04, Qt6,
# linuxdeploy; scripts/docker/appimage-base/Dockerfile, used unchanged) and
# follows upstream's recipe in .circleci/config.yml, with these differences:
#   - Python is off (ENABLE_PYTHON=OFF, no linuxdeploy Python plugin): the
#     fork's MCP server runs no code but the OpenSCAD language (H-11 `code`);
#   - the MCP server is on and EXPERIMENTAL=ON, as in the fork's CI;
#   - the source is the release tarball, not a git checkout.
#
# Usage: scripts/agentic/release-appimage.sh TARBALL VERSION OUTDIR
# DOCKER_BUILD overrides the image build command (CI uses buildx with a
# cache); the default is "docker build".
set -euo pipefail

if [ $# -ne 3 ]; then
  echo "usage: $0 TARBALL VERSION OUTDIR" >&2
  exit 2
fi
TARBALL="$(realpath "$1")"
VERSION="$2"
mkdir -p "$3"
OUTDIR="$(realpath "$3")"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
IMAGE="${APPIMAGE_IMAGE:-agentic-openscad-appimage-base}"

# The Dockerfile only reads these two scripts from its context: a minimal
# context keeps local build folders out of the upload to the Docker daemon.
CONTEXT="$(mktemp -d)"
trap 'rm -rf "$CONTEXT"' EXIT
mkdir -p "$CONTEXT/scripts"
cp "$ROOT/scripts/uni-get-dependencies.sh" "$ROOT/scripts/check-dependencies.sh" "$CONTEXT/scripts/"

# shellcheck disable=SC2086 # DOCKER_BUILD is a command with arguments
${DOCKER_BUILD:-docker build} --file "$ROOT/scripts/docker/appimage-base/Dockerfile" \
  --target appimage-base --tag "$IMAGE" "$CONTEXT"

docker run --rm \
  -e VERSION="$VERSION" \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  -v "$TARBALL:/in/src.tar.gz:ro" \
  -v "$HERE/appimage-build-in-container.sh:/in/build.sh:ro" \
  -v "$OUTDIR:/out" \
  "$IMAGE" /in/build.sh

ls -l "$OUTDIR/agentic-openscad-${VERSION}-x86_64.AppImage"
