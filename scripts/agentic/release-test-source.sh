#!/usr/bin/env bash
# Checks that a release source tarball builds on its own: unpacks it into an
# empty folder (no git, no submodule fetch), builds the headless binary and
# the unit tests, and runs the MCP unit tests. The build dependencies must be
# installed (scripts/uni-get-dependencies.sh qt6 on Ubuntu).
#
# Usage: scripts/agentic/release-test-source.sh TARBALL VERSION [WORKDIR]
set -euo pipefail

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
  echo "usage: $0 TARBALL VERSION [WORKDIR]" >&2
  exit 2
fi
TARBALL="$(realpath "$1")"
VERSION="$2"
WORK="${3:-$(mktemp -d)}"
JOBS="${JOBS:-$(nproc)}"
mkdir -p "$WORK"
cd "$WORK"

tar -xzf "$TARBALL"
SRC="$WORK/agentic-openscad-${VERSION}"
test -d "$SRC" || { echo "error: $SRC missing from the tarball" >&2; exit 1; }
test ! -e "$SRC/.git" || { echo "error: the tarball contains .git" >&2; exit 1; }

# The build folder goes inside the source: OpenSCAD finds its resources
# (shaders, fonts, libraries) in the folder above the binary.
cmake -S "$SRC" -B "$SRC/build" -DCMAKE_BUILD_TYPE=Release -DEXPERIMENTAL=ON -DENABLE_MCP=ON -DHEADLESS=ON \
  -DCMAKE_UNITY_BUILD=OFF
cmake --build "$SRC/build" -j"$JOBS" --target OpenSCADExe OpenSCADUnitTests

REPORTED="$("$SRC/build/openscad" --version 2>&1)"
echo "$REPORTED"
[ "$REPORTED" = "OpenSCAD version ${VERSION}" ] || { echo "error: unexpected version" >&2; exit 1; }
"$SRC/build/OpenSCADUnitTests" "[mcp]" 2>&1 | tee "$WORK/unit-tests.log"
if grep -q "OpenGL Program Linker Error" "$WORK/unit-tests.log"; then
  echo "error: shaders failed to load" >&2
  exit 1
fi
echo "source tarball OK: builds headless and passes the MCP unit tests"
