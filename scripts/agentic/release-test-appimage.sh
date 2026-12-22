#!/usr/bin/env bash
# Tests a release AppImage on the machine it runs on: the reported version,
# that no Python runtime is bundled, and the end-to-end MCP client over stdio
# twice: the full scenario, and with AGENTIC_CAPABILITIES_OFF=network,foo.
# Needs python3 and xvfb-run (view_capture needs a display). Runs without
# FUSE: the AppImage is extracted on each start (APPIMAGE_EXTRACT_AND_RUN).
#
# Usage: scripts/agentic/release-test-appimage.sh APPIMAGE VERSION
set -euo pipefail

if [ $# -ne 2 ]; then
  echo "usage: $0 APPIMAGE VERSION" >&2
  exit 2
fi
APPIMAGE="$(realpath "$1")"
VERSION="$2"
HERE="$(cd "$(dirname "$0")" && pwd)"
E2E="$HERE/../../tests/agentic/e2e_client.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
export APPIMAGE_EXTRACT_AND_RUN=1
# Keep the documentation cache out of the user's home and avoid the network.
export AGENTIC_OPENSCAD_DOCS_CACHE="$WORK/docs-cache"

# Print the output even when the AppImage fails to start (e.g. a missing
# host library), so the log shows why.
REPORTED="$("$APPIMAGE" --version 2>&1)" || { echo "$REPORTED" >&2; echo "error: the AppImage did not start" >&2; exit 1; }
echo "$REPORTED"
[ "$REPORTED" = "OpenSCAD version ${VERSION}" ] || { echo "error: unexpected version" >&2; exit 1; }

(cd "$WORK" && "$APPIMAGE" --appimage-extract >/dev/null)
if find "$WORK/squashfs-root" -name 'libpython*' | grep .; then
  echo "error: the AppImage bundles a Python runtime" >&2
  exit 1
fi
echo "no Python runtime bundled"
rm -rf "$WORK/squashfs-root"

xvfb-run -a python3 "$E2E" --stdio "$APPIMAGE" --expect-mode headless
AGENTIC_CAPABILITIES_OFF=network,foo xvfb-run -a python3 "$E2E" --stdio "$APPIMAGE" --expect-network-off
echo "AppImage OK"
