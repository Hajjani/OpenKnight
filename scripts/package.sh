#!/usr/bin/env bash
# Stage a self-contained OpenKnight app directory and tarball.
# Stockfish (GPLv3) is NOT bundled; install it separately or run
# scripts/fetch_engine.sh inside the extracted package.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build}"
DIST_DIR="${DIST_DIR:-${ROOT}/dist}"
VERSION="$(sed -n 's/^project(OpenKnight VERSION \([^ ]*\).*/\1/p' "${ROOT}/CMakeLists.txt")"
VERSION="${VERSION:-0.1.0}"
ARCH="$(uname -m)"
OS="$(uname -s | tr '[:upper:]' '[:lower:]')"
NAME="openknight-${VERSION}-${OS}-${ARCH}"
STAGE="${DIST_DIR}/${NAME}"

if [[ ! -x "${BUILD_DIR}/openknight-server" ]]; then
  cmake -S "${ROOT}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
  cmake --build "${BUILD_DIR}" -j
fi

rm -rf "${STAGE}"
mkdir -p "${STAGE}"/{frontend,samples,docs,scripts,licenses}

install -m 0755 "${BUILD_DIR}/openknight-server" "${STAGE}/openknight-server"
install -m 0755 "${ROOT}/scripts/fetch_engine.sh" "${STAGE}/scripts/fetch_engine.sh"
cp -R "${ROOT}/frontend/." "${STAGE}/frontend/"
cp -R "${ROOT}/samples/." "${STAGE}/samples/"
cp -R "${ROOT}/docs/." "${STAGE}/docs/"
cp "${ROOT}/README.md" "${STAGE}/README.md"
cp "${ROOT}/LICENSE" "${STAGE}/LICENSE"
cp "${ROOT}/third_party/nlohmann/LICENSE.MIT" "${STAGE}/licenses/nlohmann-json-LICENSE.MIT"
cp "${ROOT}/third_party/httplib/LICENSE" "${STAGE}/licenses/cpp-httplib-LICENSE"

cat > "${STAGE}/PACKAGING.txt" <<'EOF'
OpenKnight package
==================

Run:
  ./openknight-server
  then open http://127.0.0.1:8080

Stockfish is NOT bundled in this package. Install Stockfish for your system
(GPLv3) and either put the executable at .engines/stockfish inside this
directory, install it on PATH, or start with OPENKNIGHT_ENGINE=/path/to/stockfish.
See docs/LICENSES.md for GPLv3 obligations if you redistribute Stockfish.
EOF

TARBALL="${DIST_DIR}/${NAME}.tar.gz"
tar -czf "${TARBALL}" -C "${DIST_DIR}" "${NAME}"
echo "Packaged ${STAGE}"
echo "Created  ${TARBALL}"
