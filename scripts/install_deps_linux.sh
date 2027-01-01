#!/usr/bin/env bash
# Install OpenKnight build/runtime dependencies on Linux.
# Auto-detects the distribution family and package manager.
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
    die "root privileges are required (install sudo or run as root)"
  fi
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  cat <<'EOF'
Usage: scripts/install_deps_linux.sh

Installs a C++17 compiler, CMake, curl, Python 3 (for tests), and Stockfish.
Supported package managers/families: apt (Debian/Ubuntu/Mint/...),
dnf/yum (Fedora/RHEL/CentOS/Rocky/Alma/...), pacman (Arch/Manjaro/...),
zypper (openSUSE/SLES), apk (Alpine), xbps (Void), eopkg (Solus),
emerge (Gentoo/Funtoo). Stockfish falls back to scripts/fetch_engine.sh.
EOF
  exit 0
fi

DISTRO_ID="unknown"
DISTRO_LIKE=""
DISTRO_NAME="Linux"
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  . /etc/os-release
  DISTRO_ID="${ID:-unknown}"
  DISTRO_LIKE="${ID_LIKE:-}"
  DISTRO_NAME="${PRETTY_NAME:-${NAME:-${DISTRO_ID}}}"
fi
log "Detected ${DISTRO_NAME} (id=${DISTRO_ID}${DISTRO_LIKE:+, like=${DISTRO_LIKE}})"

family=" ${DISTRO_ID} ${DISTRO_LIKE} "
manager=""
case "${family}" in
  *" debian "*|*" ubuntu "*|*" linuxmint "*|*" pop "*|*" raspbian "*|*" elementary "*|*" zorin "*|*" kali "*|*" devuan "*)
    manager="apt" ;;
  *" fedora "*|*" rhel "*|*" centos "*|*" rocky "*|*" almalinux "*|*" ol "*|*" amzn "*)
    if command -v dnf >/dev/null 2>&1; then manager="dnf"; else manager="yum"; fi ;;
  *" arch "*|*" archlinux "*|*" manjaro "*|*" endeavouros "*|*" garuda "*|*" artix "*|*" cachyos "*)
    manager="pacman" ;;
  *" opensuse "*|*" suse "*|*" sles "*|*" sled "*)
    manager="zypper" ;;
  *" alpine "*)
    manager="apk" ;;
  *" void "*)
    manager="xbps" ;;
  *" solus "*)
    manager="eopkg" ;;
  *" gentoo "*|*" funtoo "*)
    manager="emerge" ;;
esac

# Fall back to package-manager detection if /etc/os-release was unusual.
if [[ -z "${manager}" ]]; then
  if command -v apt-get >/dev/null 2>&1; then manager="apt"
  elif command -v dnf >/dev/null 2>&1; then manager="dnf"
  elif command -v yum >/dev/null 2>&1; then manager="yum"
  elif command -v pacman >/dev/null 2>&1; then manager="pacman"
  elif command -v zypper >/dev/null 2>&1; then manager="zypper"
  elif command -v apk >/dev/null 2>&1; then manager="apk"
  elif command -v xbps-install >/dev/null 2>&1; then manager="xbps"
  elif command -v eopkg >/dev/null 2>&1; then manager="eopkg"
  elif command -v emerge >/dev/null 2>&1; then manager="emerge"
  fi
fi

[[ -n "${manager}" ]] || die "could not determine a supported package manager for ${DISTRO_NAME}"

log "Using package manager: ${manager}"

core_packages=()
stockfish_package="stockfish"

case "${manager}" in
  apt)
    core_packages=(build-essential cmake curl ca-certificates python3)
    log "Updating package lists..."
    run_root apt-get update
    run_root env DEBIAN_FRONTEND=noninteractive apt-get install -y "${core_packages[@]}"
    ;;
  dnf)
    core_packages=(gcc-c++ make cmake curl ca-certificates python3)
    run_root dnf install -y "${core_packages[@]}"
    ;;
  yum)
    core_packages=(gcc-c++ make cmake curl ca-certificates python3)
    run_root yum install -y "${core_packages[@]}"
    ;;
  pacman)
    core_packages=(base-devel cmake curl ca-certificates python)
    run_root pacman -Sy --needed --noconfirm "${core_packages[@]}"
    ;;
  zypper)
    core_packages=(gcc-c++ make cmake curl ca-certificates python3)
    run_root zypper --non-interactive --gpg-auto-import-keys refresh
    run_root zypper --non-interactive install -y "${core_packages[@]}"
    ;;
  apk)
    core_packages=(build-base cmake curl ca-certificates python3)
    run_root apk add --no-cache "${core_packages[@]}"
    ;;
  xbps)
    core_packages=(base-devel cmake curl ca-certificates python3)
    run_root xbps-install -Sy "${core_packages[@]}"
    ;;
  eopkg)
    core_packages=(gcc make cmake curl ca-certificates python3)
    run_root eopkg install -y "${core_packages[@]}"
    ;;
  emerge)
    core_packages=(sys-devel/gcc dev-build/cmake net-misc/curl app-misc/ca-certificates dev-lang/python)
    stockfish_package="games-board/stockfish"
    run_root emerge --noreplace "${core_packages[@]}"
    ;;
esac

log "Installing Stockfish package (if available)..."
case "${manager}" in
  apt) run_root env DEBIAN_FRONTEND=noninteractive apt-get install -y "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  dnf) run_root dnf install -y "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  yum) run_root yum install -y "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  pacman) run_root pacman -S --needed --noconfirm "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  zypper) run_root zypper --non-interactive install -y "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  apk) run_root apk add --no-cache "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  xbps) run_root xbps-install -Sy "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  eopkg) run_root eopkg install -y "${stockfish_package}" || warn "Stockfish package unavailable" ;;
  emerge) run_root emerge --noreplace "${stockfish_package}" || warn "Stockfish package unavailable" ;;
esac

have_stockfish() {
  command -v stockfish >/dev/null 2>&1 && return 0
  [[ -x "${ROOT}/.engines/stockfish" ]] && return 0
  [[ -x "${ROOT}/engines/stockfish" ]] && return 0
  [[ -x /usr/games/stockfish || -x /usr/bin/stockfish || -x /usr/local/bin/stockfish ]] && return 0
  return 1
}

if ! have_stockfish; then
  if [[ -f "${ROOT}/scripts/fetch_engine.sh" ]]; then
    log "Stockfish package not found; trying scripts/fetch_engine.sh..."
    bash "${ROOT}/scripts/fetch_engine.sh" || warn "Could not download Stockfish automatically"
  fi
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
