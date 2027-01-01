#!/usr/bin/env bash
# Download the official Stockfish binary for this platform into .engines/.
# Stockfish is third-party GPLv3 software: it is NOT part of OpenKnight and is
# not covered by OpenKnight's own license. See docs/LICENSES.md.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${OPENKNIGHT_ENGINE_DIR:-${ROOT}/.engines}"
BIN="${DEST}/stockfish"

if [[ -x "${BIN}" ]]; then
  echo "Stockfish already present at ${BIN}"
  exit 0
fi

if ! command -v curl >/dev/null 2>&1; then
  echo "error: curl is required to download Stockfish" >&2
  exit 1
fi

os="$(uname -s)"
arch="$(uname -m)"

case "${os}" in
  Linux|Darwin|FreeBSD) ;;
  *)
    echo "error: automatic Stockfish download is not supported on ${os}" >&2
    echo "       install Stockfish with your package manager and set OPENKNIGHT_ENGINE." >&2
    exit 1
    ;;
esac

echo "Fetching latest Stockfish release metadata..."
api="https://api.github.com/repos/official-stockfish/Stockfish/releases/latest"
release_json="$(curl -fsSL -H 'User-Agent: OpenKnight' "${api}")"
urls="$(printf '%s\n' "${release_json}" | sed -n 's/.*"browser_download_url"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p')"

pick_url() {
  printf '%s\n' "${urls}" | grep -E "$1" | head -n 1 || true
}

url=""
case "${os}" in
  Linux)
    case "${arch}" in
      x86_64|amd64)
        if grep -qiE '(^|[[:space:]])avx2([[:space:]]|$)' /proc/cpuinfo 2>/dev/null; then
          url="$(pick_url 'stockfish-ubuntu-x64-avx2.*\.tar$')"
        fi
        if [[ -z "${url}" ]]; then
          url="$(pick_url 'stockfish-ubuntu-x64-sse41-popcnt.*\.tar$')"
        fi
        if [[ -z "${url}" ]]; then
          url="$(pick_url 'stockfish-ubuntu-x64\.tar$')"
        fi
        ;;
      aarch64|arm64)
        url="$(pick_url 'stockfish-ubuntu-.*(arm64|aarch64).*\.tar$')"
        ;;
    esac
    ;;
  Darwin)
    case "${arch}" in
      arm64|aarch64)
        url="$(pick_url 'stockfish-macos-(m1|arm64).*\.tar$')"
        ;;
      x86_64)
        if { sysctl -n machdep.cpu.features machdep.cpu.leaf7_features 2>/dev/null || true; } | grep -qi avx2; then
          url="$(pick_url 'stockfish-macos-x86-64-avx2.*\.tar$')"
        fi
        if [[ -z "${url}" ]]; then
          url="$(pick_url 'stockfish-macos-x86-64.*\.tar$')"
        fi
        ;;
    esac
    ;;
  FreeBSD)
    url="$(pick_url 'stockfish-freebsd.*\.tar$')"
    ;;
esac

if [[ -z "${url}" ]]; then
  echo "error: no prebuilt Stockfish asset matched ${os}/${arch}." >&2
  echo "       Install Stockfish with your package manager and set OPENKNIGHT_ENGINE." >&2
  exit 1
fi

echo "Downloading ${url}"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/openknight-stockfish.XXXXXX")"
trap 'rm -rf "${tmp}"' EXIT
archive="${tmp}/stockfish-download"
curl -fL --retry 3 -o "${archive}" "${url}"

mkdir -p "${tmp}/extract"
case "${url}" in
  *.tar)
    tar -xf "${archive}" -C "${tmp}/extract"
    ;;
  *.tar.gz|*.tgz)
    tar -xzf "${archive}" -C "${tmp}/extract"
    ;;
  *.zip)
    if ! command -v unzip >/dev/null 2>&1; then
      echo "error: unzip is required to extract ${url}" >&2
      exit 1
    fi
    unzip -q "${archive}" -d "${tmp}/extract"
    ;;
  *)
    echo "error: unsupported archive type: ${url}" >&2
    exit 1
    ;;
esac

bin="$(find "${tmp}/extract" -type f \( -name stockfish -o -name 'stockfish.exe' \) | head -n 1 || true)"
if [[ -z "${bin}" || ! -f "${bin}" ]]; then
  echo "error: downloaded archive did not contain a stockfish executable" >&2
  exit 1
fi

mkdir -p "${DEST}"
if command -v install >/dev/null 2>&1; then
  install -m 0755 "${bin}" "${BIN}"
else
  cp "${bin}" "${BIN}"
  chmod 0755 "${BIN}"
fi

copying="$(find "${tmp}/extract" -type f -iname 'Copying.txt' | head -n 1 || true)"
if [[ -n "${copying}" && -f "${copying}" ]]; then
  cp "${copying}" "${DEST}/Copying.txt"
else
  curl -fsSL -H 'User-Agent: OpenKnight' \
    "https://raw.githubusercontent.com/official-stockfish/Stockfish/master/Copying.txt" \
    -o "${DEST}/Copying.txt" || true
fi

echo "Stockfish installed at ${BIN}"
echo "GPLv3 license/notice text: ${DEST}/Copying.txt"
echo "If your shell does not find it automatically, set OPENKNIGHT_ENGINE=${BIN}"
