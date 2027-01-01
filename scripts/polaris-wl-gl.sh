#!/usr/bin/env bash
# Build the OpenGL test client for Wayland.
# usage: polaris-wl-gl.sh <gl-desktop> <c-sdk>
set -euo pipefail
gl_dir=$(realpath "$1")
sdk=$(realpath "$2")
p=$gl_dir/sysroot/usr

mkdir -p "$gl_dir/apps"
xdg_xml="$p/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"
wayland-scanner client-header "$xdg_xml" "$gl_dir/apps/xdg-shell-client-protocol.h"
wayland-scanner private-code "$xdg_xml" "$gl_dir/apps/xdg-shell-protocol.c"
"$sdk/saeos-cc" -O2 -Wall -Werror -pie -I"$p/include" -I"$gl_dir/apps" \
    scripts/polaris-wl-gl.c "$gl_dir/apps/xdg-shell-protocol.c" \
    -L"$p/lib" -lwayland-client -lwayland-egl -lEGL -lGLESv2 -lm \
    -Wl,-rpath,/usr/lib -o "$gl_dir/polaris-wl-gl"
