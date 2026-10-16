#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 stignarnia
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Installs kwin-gpuswitch: source for rebuilds, rebuild script, pacman hook,
# the kwin-gpu command, then builds the plugin and loads it into the running
# Plasma session. Run with sudo from the repository folder.

set -euo pipefail

readonly MIN_KWIN=6.8.0
readonly SRC_DIR=/usr/local/src/kwin-gpuswitch
readonly LIB_DIR=/usr/local/lib/kwin-gpuswitch
readonly BIN=/usr/local/bin/kwin-gpu
readonly HOOK=/etc/pacman.d/hooks/90-kwin-gpuswitch.hook
readonly PLUGIN_ID=kwin_gpuswitch

cd "$(dirname -- "$(readlink -f -- "$0")")"

die() {
    echo "install.sh: $*" >&2
    exit 1
}

[[ $EUID -eq 0 ]] || die "run it with sudo: sudo ./install.sh"

# KWin version
command -v kwin_wayland >/dev/null || die "KWin for Wayland (kwin_wayland) is not installed"
kwin_version=$(kwin_wayland --version 2>/dev/null | awk '{print $2}')
[[ -n $kwin_version ]] || die "could not read the KWin version"
if [[ $(printf '%s\n' "$MIN_KWIN" "$kwin_version" | sort -V | head -n1) != "$MIN_KWIN" ]]; then
    die "kwin-gpuswitch needs KWin $MIN_KWIN or newer, but KWin $kwin_version is installed"
fi

# Build requirements
missing=()
arch_packages=()
command -v cmake >/dev/null || { missing+=("cmake"); arch_packages+=("cmake"); }
command -v make >/dev/null || { missing+=("make"); arch_packages+=("base-devel"); }
command -v c++ >/dev/null || { missing+=("a C++ compiler"); arch_packages+=("base-devel"); }
[[ -f /usr/share/ECM/cmake/ECMConfig.cmake ]] || { missing+=("extra-cmake-modules"); arch_packages+=("extra-cmake-modules"); }
[[ -f /usr/include/vulkan/vulkan_core.h ]] || { missing+=("Vulkan headers"); arch_packages+=("vulkan-headers"); }
[[ -f /usr/include/kwin/compositor.h ]] || { missing+=("KWin development headers"); arch_packages+=("kwin"); }
command -v busctl >/dev/null || missing+=("busctl (systemd)")
if ((${#missing[@]})); then
    echo "install.sh: missing build requirements:" >&2
    printf '  - %s\n' "${missing[@]}" >&2
    if command -v pacman >/dev/null && ((${#arch_packages[@]})); then
        echo "Install them with: sudo pacman -S --needed $(printf '%s\n' "${arch_packages[@]}" | sort -u | tr '\n' ' ')" >&2
    fi
    exit 1
fi

echo "==> Installing files"
rm -rf -- "$SRC_DIR"
install -d -m 0755 "$SRC_DIR"
cp -r CMakeLists.txt src "$SRC_DIR/"
install -D -m 0755 packaging/rebuild "$LIB_DIR/rebuild"
install -D -m 0755 bin/kwin-gpu "$BIN"
if command -v pacman >/dev/null && [[ -d /etc/pacman.d ]]; then
    install -D -m 0644 packaging/90-kwin-gpuswitch.hook "$HOOK"
    echo "    pacman hook installed: the plugin is rebuilt after every KWin update"
else
    echo "    no pacman found: run 'sudo $LIB_DIR/rebuild' after each KWin update"
fi

echo "==> Building the plugin for KWin $kwin_version"
"$LIB_DIR/rebuild" || die "the build failed, see /var/cache/kwin-gpuswitch/build.log"

echo "==> Loading the plugin into the running session"
user=${SUDO_USER:-}
if [[ -z $user || $user == root ]]; then
    echo "    no desktop user detected (run through sudo from your session to load it now)"
    echo "    KWin loads it automatically at your next login"
    exit 0
fi
uid=$(id -u -- "$user")
runtime_dir=/run/user/$uid
if [[ ! -S $runtime_dir/bus ]]; then
    echo "    $user has no running session bus; KWin loads the plugin at the next login"
    exit 0
fi

in_session() {
    sudo -u "$user" env XDG_RUNTIME_DIR="$runtime_dir" DBUS_SESSION_BUS_ADDRESS="unix:path=$runtime_dir/bus" "$@"
}

loaded=$(in_session busctl --user get-property org.kde.KWin /Plugins org.kde.KWin.Plugins LoadedPlugins 2>/dev/null) || {
    echo "    KWin is not running in $user's session; it loads the plugin at the next login"
    exit 0
}
if [[ $loaded == *"\"$PLUGIN_ID"* ]]; then
    # KWin keeps a loaded plugin library for the whole session.
    echo "    already loaded in this session; the build just installed is used from the next login"
else
    result=$(in_session busctl --user call org.kde.KWin /Plugins org.kde.KWin.Plugins LoadPlugin s "$PLUGIN_ID" 2>&1) || true
    [[ $result == "b true" ]] || die "KWin refused to load the plugin ($result), see: journalctl --user -u plasma-kwin_wayland -b"
    echo "    loaded"
fi

echo
in_session "$BIN" status || true
