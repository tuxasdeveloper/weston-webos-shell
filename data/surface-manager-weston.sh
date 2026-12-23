#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Starts Weston with the webOS shell in place of surface-manager. Run by
# surface-manager-daemon.service, with the same settings from configd.

config() {
    luna-send -n 1 -w 5000 -a com.webos.surfacemanager luna://com.webos.service.config/getConfigs \
        "{\"configNames\":[\"com.webos.surfacemanager.$1\"]}"
}

# <width>x<height>+<x>+<y>r<rotation>[s<scale>]
geometry=$(config compositorGeometry | grep -oE '[0-9]+x[0-9]+[+-][0-9]+[+-][0-9]+r[0-9]+') || geometry=1920x1080+0+0r0
case $(config autoGeometry) in
    *'autoGeometry":true'*) mode=preferred ;;
    *) mode=${geometry%%[+-]*} ;;
esac
case ${geometry##*r} in
    90) transform=rotate-90 ;;
    180) transform=rotate-180 ;;
    270) transform=rotate-270 ;;
    *) transform=normal ;;
esac

ini=$XDG_RUNTIME_DIR/weston.ini
{
    # Drawn without alpha, as the display shows none.
    echo "[core]"
    echo "shell=webos-shell.so"
    echo "gbm-format=xrgb8888"
    echo "idle-time=0"
    echo "require-input=false"
    for path in /sys/class/drm/card*-*; do
        [ -e "$path/status" ] || continue
        name=${path##*/}
        echo
        echo "[output]"
        echo "name=${name#*-}"
        echo "mode=$mode"
        echo "transform=$transform"
    done
    # For what a product wants to be different
    [ -f /etc/surface-manager.d/weston.ini ] && cat /etc/surface-manager.d/weston.ini
} > "$ini"

export WEBOS_COMPOSITOR_DAEMON=1
# There is no login session: Weston opens the devices itself, as root.
export LIBSEAT_BACKEND=${LIBSEAT_BACKEND:-builtin}
export SEATD_VTBOUND=${SEATD_VTBOUND:-0}

exec /usr/bin/weston --backend=drm --config="$ini" --socket="${WAYLAND_DISPLAY:-wayland-0}" ${WESTON_OPTIONS}
