#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 stignarnia
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Unloads kwin-gpuswitch from the running session and removes every installed
# file. Run with sudo.

set -euo pipefail

readonly SRC_DIR=/usr/local/src/kwin-gpuswitch
readonly LIB_DIR=/usr/local/lib/kwin-gpuswitch
readonly BIN=/usr/local/bin/kwin-gpu
readonly HOOK=/etc/pacman.d/hooks/90-kwin-gpuswitch.hook
readonly STATE_DIR=/var/lib/kwin-gpuswitch
readonly WORK_DIR=/var/cache/kwin-gpuswitch
readonly PLUGIN_ID=kwin_gpuswitch

[[ $EUID -eq 0 ]] || { echo "uninstall.sh: run it with sudo: sudo ./uninstall.sh" >&2; exit 1; }

user=${SUDO_USER:-}
if [[ -n $user && $user != root ]]; then
    runtime_dir=/run/user/$(id -u -- "$user")
    if [[ -S $runtime_dir/bus ]]; then
        sudo -u "$user" env XDG_RUNTIME_DIR="$runtime_dir" DBUS_SESSION_BUS_ADDRESS="unix:path=$runtime_dir/bus" \
            busctl --user call org.kde.KWin /Plugins org.kde.KWin.Plugins UnloadPlugin s "$PLUGIN_ID" >/dev/null 2>&1 \
            && echo "==> Unloaded the plugin from the running session"
    fi
fi

echo "==> Removing files"
plugin=""
[[ -f $STATE_DIR/plugin-path ]] && plugin=$(<"$STATE_DIR/plugin-path")
for path in "$plugin" "$HOOK" "$BIN" "$LIB_DIR" "$SRC_DIR" "$STATE_DIR" "$WORK_DIR"; do
    [[ -n $path && -e $path ]] || continue
    rm -rf -- "$path"
    echo "    removed $path"
done

echo "Done. KWin keeps compositing on its current GPU until you log out; from the next login it uses its default choice."
