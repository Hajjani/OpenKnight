#!/usr/bin/env bash
# Auto-detect the OS and install OpenKnight's dependencies.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

case "$(uname -s)" in
  Linux)
    exec bash "${SCRIPT_DIR}/install_deps_linux.sh" "$@"
    ;;
  Darwin)
    exec bash "${SCRIPT_DIR}/install_deps_macos.sh" "$@"
    ;;
  FreeBSD|OpenBSD|NetBSD|DragonFly)
    exec bash "${SCRIPT_DIR}/install_deps_bsd.sh" "$@"
    ;;
  MINGW*|MSYS*|CYGWIN*)
    if command -v powershell.exe >/dev/null 2>&1; then
      win_script="$(cygpath -w "${SCRIPT_DIR}/install_deps_windows.ps1" 2>/dev/null || printf '%s' "${SCRIPT_DIR}/install_deps_windows.ps1")"
      exec powershell.exe -NoProfile -ExecutionPolicy Bypass -File "${win_script}" "$@"
    fi
    echo "error: run scripts/install_deps_windows.ps1 from PowerShell on Windows" >&2
    exit 1
    ;;
  *)
    echo "error: unsupported operating system: $(uname -s)" >&2
    echo "       supported: Linux, macOS, FreeBSD, OpenBSD, NetBSD, DragonFly BSD, Windows (MSYS2/PowerShell)" >&2
    exit 1
    ;;
esac
