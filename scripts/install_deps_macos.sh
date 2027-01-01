#!/usr/bin/env bash
# Install OpenKnight build/runtime dependencies on macOS.
# Uses Homebrew (installed if missing) or MacPorts when available.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

log() { printf '[deps] %s\n' "$*"; }
warn() { printf '[deps] warning: %s\n' "$*" >&2; }
die() { printf '[deps] error: %s\n' "$*" >&2; exit 1; }

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  cat <<'EOF'
Usage: scripts/install_deps_macos.sh

Installs Xcode Command Line Tools (if missing), CMake, curl, Python 3
(optional, for tests), and Stockfish using Homebrew (or MacPorts if present).
Stockfish falls back to scripts/fetch_engine.sh if the package is unavailable.
EOF
  exit 0
fi

[[ "$(uname -s)" == "Darwin" ]] || die "this script is for macOS (Darwin)"

if ! xcode-select -p >/dev/null 2>&1; then
  log "Xcode Command Line Tools are required."
  xcode-select --install || true
  die "finish the Command Line Tools installation, then re-run this script"
fi

run_root() {
  if [[ "${EUID:-$(id -u)}" -eq 0 ]]; then
    "$@"
  elif command -v sudo >/dev/null 2>&1; then
    sudo "$@"
  else
    die "root privileges are required"
  fi
}

have_stockfish() {
  command -v stockfish >/dev/null 2>&1 && return 0
  [[ -x "${ROOT}/.engines/stockfish" ]] && return 0
  [[ -x "${ROOT}/engines/stockfish" ]] && return 0
  [[ -x /opt/homebrew/bin/stockfish || -x /usr/local/bin/stockfish || -x /opt/local/bin/stockfish ]] && return 0
  return 1
}

# Add common Homebrew locations to PATH for Apple Silicon and Intel.
add_brew_to_path() {
  local brew_bin
  for brew_bin in /opt/homebrew/bin/brew /usr/local/bin/brew; do
    if [[ -x "${brew_bin}" ]]; then
      eval "$("${brew_bin}" shellenv)"
      return 0
    fi
  done
  return 1
}

if ! command -v brew >/dev/null 2>&1; then
  add_brew_to_path || true
fi

if command -v brew >/dev/null 2>&1; then
  log "Using Homebrew"
  export HOMEBREW_NO_AUTO_UPDATE="${HOMEBREW_NO_AUTO_UPDATE:-1}"

  packages=(cmake)
  command -v curl >/dev/null 2>&1 || packages+=(curl)
  command -v python3 >/dev/null 2>&1 || packages+=(python)
  brew install "${packages[@]}"

  if ! brew install stockfish; then
    warn "Homebrew Stockfish formula unavailable"
  fi
elif command -v port >/dev/null 2>&1; then
  log "Using MacPorts"
  packages=(cmake curl)
  command -v python3 >/dev/null 2>&1 || packages+=(python3)
  run_root port install "${packages[@]}"
  if ! run_root port install stockfish; then
    warn "MacPorts stockfish port unavailable"
  fi
else
  log "Homebrew not found; installing Homebrew..."
  tmp="$(mktemp "${TMPDIR:-/tmp}/openknight-brew.XXXXXX")"
  trap 'rm -f "${tmp}"' EXIT
  curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh -o "${tmp}"
  /bin/bash "${tmp}"
  rm -f "${tmp}"
  trap - EXIT

  if ! command -v brew >/dev/null 2>&1; then
    add_brew_to_path || die "Homebrew was installed but brew is not on PATH"
  fi

  export HOMEBREW_NO_AUTO_UPDATE="${HOMEBREW_NO_AUTO_UPDATE:-1}"
  packages=(cmake)
  command -v curl >/dev/null 2>&1 || packages+=(curl)
  command -v python3 >/dev/null 2>&1 || packages+=(python)
  brew install "${packages[@]}"
  brew install stockfish || warn "Homebrew Stockfish formula unavailable"
fi

if ! have_stockfish; then
  log "Stockfish package not found; trying scripts/fetch_engine.sh..."
  bash "${ROOT}/scripts/fetch_engine.sh" || warn "Could not download Stockfish automatically"
fi

missing=0
for tool in c++ cmake curl; do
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
