#!/usr/bin/env bash
# Runs inside the AppImage build image; started by release-appimage.sh, which
# mounts the source tarball at /in/src.tar.gz and the output folder at /out
# and sets VERSION, HOST_UID and HOST_GID.
set -euo pipefail

mkdir -p /work
cd /work
tar -xzf /in/src.tar.gz
SRC="/work/agentic-openscad-${VERSION}"

cmake -S "$SRC" -B build \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DCMAKE_BUILD_TYPE=Release \
  -DUSE_BUILTIN_OPENCSG=ON \
  -DMANIFOLD_PYBIND=OFF \
  -DMANIFOLD_TEST=OFF \
  -DENABLE_PYTHON=OFF \
  -DENABLE_TESTS=OFF \
  -DUSE_QT6=ON \
  -DEXPERIMENTAL=ON \
  -DENABLE_MCP=ON
cmake --build build -j"$(nproc)"
DESTDIR=/work/AppDir cmake --install build

export PATH=/appimage/usr/bin:"$PATH"
export EXTRA_QT_PLUGINS=svg
export LINUXDEPLOY_OUTPUT_VERSION="$VERSION"
export QMAKE=/usr/bin/qmake6
echo "linuxdeploy: $(linuxdeploy --version 2>&1 | head -1)"
linuxdeploy --plugin qt --output appimage --appdir AppDir

OUT="/out/agentic-openscad-${VERSION}-x86_64.AppImage"
mv -v OpenSCAD-*.AppImage "$OUT"
chown "$HOST_UID:$HOST_GID" "$OUT"
