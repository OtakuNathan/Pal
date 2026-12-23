#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Install a packaged Pal release.

The Pal wheel must be beside this script unless --wheel is supplied.
A custom runtime-root overlay is optional and applied only with --overlay.

Usage:
  ./install-pal.sh [options]

Options:
  --runtime-root PATH  Pal runtime root (default: $PAL_RUNTIME_ROOT or ~/.pal)
  --install-root PATH  Dedicated Pal virtualenv root
                       (default: $PAL_INSTALL_ROOT or ~/.local/share/pal)
  --bin-dir PATH       Directory for the pal launcher
                       (default: $PAL_BIN_DIR or ~/.local/bin)
  --wheel PATH         Pal wheel to install
  --overlay PATH       Optional custom runtime-root overlay archive to extract
  --providers-dir PATH Directory containing provider wheels
                       (default: providers/ beside this script, when present)
  --no-providers       Do not install bundled provider wheels
  --service-name NAME  systemd user service to restart on Linux
                       (default: $PAL_SERVICE_NAME or pal.service)
  --no-service-restart Do not stop or restart a running Pal service
  -h, --help           Show this help

Environment:
  PAL_PYTHON           Python executable to use on Linux (must be 3.11+)

On macOS the installer always uses Homebrew Python. If Homebrew is absent, the
official Homebrew installer is run first.
EOF
}

fail() {
  echo "install-pal: $*" >&2
  exit 1
}

find_homebrew() {
  local candidate
  if command -v brew >/dev/null 2>&1; then
    command -v brew
    return 0
  fi
  for candidate in /opt/homebrew/bin/brew /usr/local/bin/brew; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

find_packaged_artifact() {
  local pattern="$1"
  local label="$2"
  local candidate
  local found=""
  local count=0

  for candidate in "$script_dir"/$pattern; do
    if [[ -f "$candidate" ]]; then
      found="$candidate"
      count=$((count + 1))
    fi
  done
  if [[ "$count" -eq 0 ]]; then
    fail "no $label found beside $script_path"
  fi
  if [[ "$count" -ne 1 ]]; then
    fail "expected exactly one $label beside $script_path, found $count"
  fi
  echo "$found"
}

script_path="${BASH_SOURCE[0]}"
script_dir="$(cd "$(dirname "$script_path")" && pwd)"
runtime_root="${PAL_RUNTIME_ROOT:-$HOME/.pal}"
install_root="${PAL_INSTALL_ROOT:-$HOME/.local/share/pal}"
bin_dir="${PAL_BIN_DIR:-$HOME/.local/bin}"
wheel_path=""
overlay_path=""
providers_dir=""
bundled_providers=1
install_providers=1
service_name="${PAL_SERVICE_NAME:-pal.service}"
restart_service=1

while [[ "$#" -gt 0 ]]; do
  case "$1" in
    --runtime-root)
      [[ "$#" -ge 2 ]] || fail "--runtime-root requires a path"
      runtime_root="$2"
      shift 2
      ;;
    --install-root)
      [[ "$#" -ge 2 ]] || fail "--install-root requires a path"
      install_root="$2"
      shift 2
      ;;
    --bin-dir)
      [[ "$#" -ge 2 ]] || fail "--bin-dir requires a path"
      bin_dir="$2"
      shift 2
      ;;
    --wheel)
      [[ "$#" -ge 2 ]] || fail "--wheel requires a path"
      wheel_path="$2"
      shift 2
      ;;
    --overlay)
      [[ "$#" -ge 2 ]] || fail "--overlay requires a path"
      overlay_path="$2"
      shift 2
      ;;
    --providers-dir)
      [[ "$#" -ge 2 ]] || fail "--providers-dir requires a path"
      bundled_providers=0
      providers_dir="$2"
      shift 2
      ;;
    --no-providers)
      install_providers=0
      shift
      ;;
    --service-name)
      [[ "$#" -ge 2 ]] || fail "--service-name requires a name"
      service_name="$2"
      shift 2
      ;;
    --no-service-restart)
      restart_service=0
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      fail "unknown option: $1"
      ;;
  esac
done

if [[ -z "$wheel_path" ]]; then
  wheel_path="$(find_packaged_artifact 'pal_v2-*.whl' 'Pal wheel')"
fi
[[ -f "$wheel_path" ]] || fail "wheel does not exist: $wheel_path"
if [[ -n "$overlay_path" ]]; then
  [[ -f "$overlay_path" ]] || fail "runtime-root overlay does not exist: $overlay_path"
fi
if [[ -z "$providers_dir" && -d "$script_dir/providers" ]]; then
  providers_dir="$script_dir/providers"
fi
provider_wheels=()
if [[ "$install_providers" -eq 1 && -n "$providers_dir" ]]; then
  [[ -d "$providers_dir" ]] || fail "providers directory does not exist: $providers_dir"
  for candidate in "$providers_dir"/pal_channel_provider_*.whl; do
    if [[ -f "$candidate" ]]; then
      provider_wheels+=("$candidate")
    fi
  done
  if [[ "${#provider_wheels[@]}" -eq 0 ]]; then
    fail "no provider wheels found in $providers_dir"
  fi
fi
existing_runtime=0
if [[ -f "$runtime_root/pal.sqlite3" ]]; then
  existing_runtime=1
fi

platform="$(uname -s)"
case "$platform" in
  Linux)
    python_bin="${PAL_PYTHON:-}"
    if [[ -z "$python_bin" ]]; then
      python_bin="$(command -v python3 || true)"
    fi
    [[ -n "$python_bin" && -x "$python_bin" ]] \
      || fail "Python 3 was not found; install Python 3.11+ or set PAL_PYTHON"
    ;;
  Darwin)
    brew_bin="$(find_homebrew || true)"
    if [[ -z "$brew_bin" ]]; then
      command -v curl >/dev/null 2>&1 \
        || fail "curl is required to install Homebrew"
      echo "Homebrew not found; running the official Homebrew installer..."
      /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
      brew_bin="$(find_homebrew || true)"
    fi
    [[ -n "$brew_bin" ]] || fail "Homebrew installation completed but brew was not found"

    echo "Ensuring Homebrew Python is installed..."
    "$brew_bin" install python
    brew_prefix="$("$brew_bin" --prefix)"
    python_formula_prefix="$("$brew_bin" --prefix python)"
    python_bin=""
    for candidate in \
      "$brew_prefix/bin/python3" \
      "$python_formula_prefix/libexec/bin/python3" \
      "$python_formula_prefix/bin/python3"; do
      if [[ -x "$candidate" ]]; then
        python_bin="$candidate"
        break
      fi
    done
    [[ -n "$python_bin" ]] || fail "Homebrew Python was installed but python3 was not found"
    ;;
  *)
    fail "unsupported operating system: $platform"
    ;;
esac

# Verify a paired native release before stopping a service or clearing its venv.
native_bundle=0
install_wheels=("$wheel_path")
if [[ "$native_bundle" -eq 1 || -e "$script_dir/native.json" || -e "$script_dir/native" || -e "$script_dir/native_bundle.py" ]]; then
  "$python_bin" -I "$script_dir/native_bundle.py" "$script_dir" "$wheel_path"
  native_bundle=1
  if [[ -d "$script_dir/dependencies" ]]; then
    install_wheels+=("$script_dir"/dependencies/*.whl)
  fi
fi

service_was_active=0
service_stopped=0
restore_service_after_failure() {
  local status="$?"
  trap - EXIT
  if [[ "$status" -ne 0 && "$service_stopped" -eq 1 ]]; then
    echo "Installation failed; attempting to restart $service_name..." >&2
    systemctl --user start "$service_name" >/dev/null 2>&1 || true
  fi
  exit "$status"
}
trap restore_service_after_failure EXIT

if [[ "$platform" == "Linux" && "$restart_service" -eq 1 ]]; then
  if command -v systemctl >/dev/null 2>&1 \
    && systemctl --user is-active --quiet "$service_name"; then
    service_was_active=1
    echo "Stopping running Pal service $service_name before replacing its virtualenv..."
    systemctl --user stop "$service_name"
    service_stopped=1
  fi
fi

"$python_bin" - <<'PY'
from __future__ import annotations

import sys

if sys.version_info < (3, 11):
    raise SystemExit(
        "Pal requires Python 3.11+, found "
        f"{sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}"
    )
print(f"Using Python {sys.version.split()[0]} at {sys.executable}")
PY

venv_dir="$install_root/venv"
venv_python="$venv_dir/bin/python"
pal_bin="$venv_dir/bin/pal"

mkdir -p "$install_root"
echo "Creating Pal virtual environment at $venv_dir..."
"$python_bin" -m venv --clear "$venv_dir"

echo "Installing $(basename "$wheel_path")..."
"$venv_python" -m pip install --upgrade "${install_wheels[@]}"

if [[ "$native_bundle" -eq 1 ]]; then
  "$venv_python" -I "$script_dir/native_bundle.py" "$script_dir" "$wheel_path" --install "$venv_dir"
fi
"$pal_bin" --help >/dev/null

mkdir -p "$runtime_root"
if [[ -n "$overlay_path" ]]; then
  echo "Installing runtime-root overlay into $runtime_root..."
  tar -xzf "$overlay_path" -C "$runtime_root"
fi

if [[ "${#provider_wheels[@]}" -gt 0 ]]; then
  echo "Installing ${#provider_wheels[@]} channel-provider wheel(s)..."
  "$pal_bin" provider install \
    "${provider_wheels[@]}" \
    --runtime-root "$runtime_root" \
    --force
fi

if [[ "$install_providers" == 1 && "$bundled_providers" == 1 && "$native_bundle" == 1 ]]; then
  "$venv_python" -I - "$venv_dir/channel/providers/telegram" "$runtime_root" <<'PYTG'
from pathlib import Path
import sys
from pal.packages.service import PackageService
PackageService(Path(sys.argv[2])).install_native_telegram(Path(sys.argv[1]))
PYTG
fi

echo "Preparing and verifying built-in plugin dependencies..."
"$pal_bin" package prepare --all-builtin --runtime-root "$runtime_root"

mkdir -p "$bin_dir"
launcher="$bin_dir/pal"
if [[ -d "$launcher" && ! -L "$launcher" ]]; then
  fail "cannot install launcher because a directory exists at $launcher"
fi
rm -f "$launcher"
ln -s "$pal_bin" "$launcher"

echo
echo "Pal files installed. Preparing runtime..."
echo "  Python:       $venv_python"
echo "  Launcher:     $launcher"
echo "  Runtime root: $runtime_root"
case ":$PATH:" in
  *":$bin_dir:"*) ;;
  *) echo "  PATH note:    add $bin_dir to PATH, or invoke $launcher directly" ;;
esac

echo
if [[ "$existing_runtime" -eq 1 ]]; then
  echo "Upgrading existing Pal runtime without changing configuration..."
  "$pal_bin" setup --upgrade --runtime-root "$runtime_root"
else
  echo "Starting interactive Pal setup..."
  "$pal_bin" setup --runtime-root "$runtime_root"
fi

echo
echo "Running Pal dependency doctor..."
"$pal_bin" doctor --runtime-root "$runtime_root"

if [[ "$service_was_active" -eq 1 ]]; then
  echo
  echo "Starting upgraded Pal service $service_name..."
  systemctl --user daemon-reload
  systemctl --user start "$service_name"
  for attempt in 1 2 3 4 5 6 7 8 9 10; do
    if systemctl --user is-active --quiet "$service_name"; then
      break
    fi
    sleep 1
  done
  systemctl --user is-active --quiet "$service_name" \
    || fail "service did not become active after upgrade: $service_name"
  service_stopped=0
  echo "Pal service is active."
elif [[ "$platform" == "Linux" && "$restart_service" -eq 1 ]]; then
  echo
  echo "Pal service was not active before installation; leaving it stopped."
fi

trap - EXIT
