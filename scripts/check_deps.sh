#!/bin/sh
set -u

missing=""
need_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        missing="$missing $1"
    fi
}
need_pkg() {
    if ! pkg-config --exists "$1" 2>/dev/null; then
        missing="$missing pkg:$1"
    fi
}

for cmd in cc make pkg-config curl gzip cargo rustc wayland-scanner; do
    need_cmd "$cmd"
done
for pkg in x11 xtst wayland-client xkbcommon; do
    need_pkg "$pkg"
done

if ! printf '%s\n' \
    '#include <X11/Xlib.h>' \
    '#include <X11/extensions/XTest.h>' \
    '#include <wayland-client.h>' \
    '#include <xkbcommon/xkbcommon.h>' \
    '#include <linux/uinput.h>' \
    '#include <linux/input-event-codes.h>' |
    ${CC:-cc} -E -x c - >/dev/null 2>&1; then
    missing="$missing headers"
fi

if [ -z "$missing" ]; then
    exit 0
fi

printf 'Missing build dependencies:%s\n' "$missing" >&2
cat >&2 <<'EOF'
Install the required packages, for example:
  Fedora:
    sudo dnf install gcc make pkgconf-pkg-config cargo rust gzip curl libX11-devel libXtst-devel wayland-devel libxkbcommon-devel kernel-headers
  Debian / Ubuntu:
    sudo apt install build-essential pkg-config cargo rustc gzip curl libx11-dev libxtst-dev libwayland-dev libxkbcommon-dev linux-libc-dev
  Arch Linux:
    sudo pacman -S base-devel pkgconf rust gzip curl libx11 libxtst wayland libxkbcommon linux-api-headers
EOF
exit 1
