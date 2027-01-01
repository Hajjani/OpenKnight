#!/usr/bin/env bash
# Install OpenKnight build/runtime dependencies on BSD systems.
# Auto-detects FreeBSD, OpenBSD, NetBSD and DragonFly BSD.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

log() { printf '[deps] %s\n' "$*"; }
warn() { printf '[deps] warning: %s\n' "$*" >&2; }
die() { printf '[deps] error: %s\n' "$*" >&2; exit 1; }

run_root() {
  if [[ "${EUID:-$(id -u)}" -eq 0 ]]; then
    "$@"
  elif command -v sudo >/dev/null 2>&1; then
    sudo "$@"
  elif command -v doas >/dev/null 2>&1; then
    doas "$@"
  else
    die "root privileges are required (install sudo/doas or run as root)"
  fi
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  cat <<'EOF'
Usage: scripts/install_deps_bsd.sh

Installs CMake, GNU make, curl, Python 3 (optional, for tests), and Stockfish
on FreeBSD (pkg), OpenBSD (pkg_add), NetBSD (pkgin) or DragonFly BSD (pkg).
Stockfish falls back to scripts/fetch_engine.sh when available.
EOF
  exit 0
fi

OS="$(uname -s)"
log "Detected ${OS}"

install_freebsd() {
  if ! command -v pkg >/dev/null 2>&1; then
    log "Bootstrapping pkg..."
    run_root env ASSUME_ALWAYS_YES=yes pkg bootstrap -f
  fi
  run_root env ASSUME_ALWAYS_YES=yes pkg install -y cmake gmake curl ca_root_nss
  run_root env ASSUME_ALWAYS_YES=yes pkg install -y python3 || warn "python3 package unavailable"
  run_root env ASSUME_ALWAYS_YES=yes pkg install -y stockfish || warn "Stockfish package unavailable"
}

install_openbsd() {
  if ! command -v pkg_add >/dev/null 2>&1; then
    die "pkg_add not found; this script expects a standard OpenBSD installation"
  fi
  run_root pkg_add -I cmake gmake curl
  run_root pkg_add -I python%3 || warn "python3 package unavailable"
  run_root pkg_add -I stockfish || warn "Stockfish package unavailable"
}

install_netbsd() {
  if command -v pkgin >/dev/null 2>&1; then
    run_root pkgin -y install cmake gmake curl
    run_root pkgin -y install python311 || warn "python311 package unavailable"
    run_root pkgin -y install stockfish || warn "Stockfish package unavailable"
  else
    die "pkgin not found; install pkgin (pkgsrc) and re-run this script"
  fi
}

install_dragonfly() {
  if ! command -v pkg >/dev/null 2>&1; then
    die "pkg not found; this script expects a standard DragonFly BSD installation"
  fi
  run_root pkg install -y cmake gmake curl
  run_root pkg install -y python311 || warn "python311 package unavailable"
  run_root pkg install -y stockfish || warn "Stockfish package unavailable"
}

case "${OS}" in
  FreeBSD) install_freebsd ;;
  OpenBSD) install_openbsd ;;
  NetBSD) install_netbsd ;;
  DragonFly) install_dragonfly ;;
  *) die "this script supports FreeBSD, OpenBSD, NetBSD and DragonFly BSD (got ${OS})" ;;
esac

have_stockfish() {
  command -v stockfish >/dev/null 2>&1 && return 0
  [[ -x "${ROOT}/.engines/stockfish" ]] && return 0
  [[ -x "${ROOT}/engines/stockfish" ]] && return 0
  [[ -x /usr/local/bin/stockfish || -x /usr/bin/stockfish ]] && return 0
  return 1
}

if ! have_stockfish; then
  log "Stockfish package not found; trying scripts/fetch_engine.sh..."
  bash "${ROOT}/scripts/fetch_engine.sh" || warn "Could not download Stockfish automatically"
fi

missing=0
compiler=""
for tool in c++ clang++ g++; do
  if command -v "${tool}" >/dev/null 2>&1; then
    compiler="${tool}"
    break
  fi
done
if [[ -n "${compiler}" ]]; then
  log "OK: compiler ${compiler} ($(command -v "${compiler}"))"
else
  warn "missing required tool: C++17 compiler (c++/clang++/g++)"
  missing=1
fi

for tool in cmake curl; do
  if command -v "${tool}" >/dev/null 2>&1; then
    log "OK: ${tool} ($(command -v "${tool}"))"
  else
    warn "missing required tool: ${tool}"
    missing=1
  fi
done

if have_stockfish; then
  log "OK: Stockfish found"
else
  warn "Stockfish not found; install it or set OPENKNIGHT_ENGINE=/path/to/stockfish"
fi

if command -v python3 >/dev/null 2>&1; then
  log "OK: python3 ($(command -v python3)) (optional, used by integration tests)"
else
  warn "python3 not found (optional, used by integration tests)"
fi

if [[ "${missing}" -ne 0 ]]; then
  die "some required dependencies are still missing"
fi
log "All required dependencies are installed."
