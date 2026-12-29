#!/usr/bin/env bash
# Build Stage 10 Polaris GLES2/GBM Sway overlay manifest (GLES2 wlroots +
# Mesa/GBM/libdrm + dmabuf-test + polaris-wl-gl + Stage 9 diagnostics).
set -euo pipefail
gl_dir=$(realpath "$1")
gfx_dir=$(realpath "$2")
sdk=$(realpath "$3")
p=$gl_dir/sysroot/usr
gp=$gfx_dir/sysroot/usr

mkdir -p "$gl_dir/apps" "$gl_dir/stripped/gbm"
xdg_xml="$p/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"
wayland-scanner client-header "$xdg_xml" "$gl_dir/apps/xdg-shell-client-protocol.h"
wayland-scanner private-code "$xdg_xml" "$gl_dir/apps/xdg-shell-protocol.c"

cc=("$sdk/saeos-cc" -O2 -Wall -Werror)
"${cc[@]}" -pie -I"$p/include" -I"$gl_dir/apps" \
    scripts/polaris-wl-gl.c "$gl_dir/apps/xdg-shell-protocol.c" \
    -L"$p/lib" -lwayland-client -lwayland-egl -lEGL -lGLESv2 -lm \
    -Wl,-rpath,/usr/lib -o "$gl_dir/polaris-wl-gl"

bash scripts/polaris-mesa-image.sh "$gfx_dir" "$sdk"

entry() {
    printf '[[file]]\nsource="%s"\ntarget="%s"\nmode=0o%s\n' "$(realpath -e "$1")" "$2" "$3"
}

{
    llvm-strip -o "$gl_dir/stripped/libwlroots-0.18.so" "$p/lib/libwlroots-0.18.so"
    entry "$gl_dir/stripped/libwlroots-0.18.so" /usr/lib/libwlroots-0.18.so 755
    for f in libdrm.so.2 libdrm_amdgpu.so.1 libgbm.so.1 libgallium-25.0.7.so libEGL.so.1 libGLESv2.so.2 libwayland-egl.so.1; do
        llvm-strip -o "$gl_dir/stripped/$f" "$gp/lib/$f"
        entry "$gl_dir/stripped/$f" "/usr/lib/$f" 755
    done
    llvm-strip -o "$gl_dir/stripped/gbm/dri_gbm.so" "$gp/lib/gbm/dri_gbm.so"
    entry "$gl_dir/stripped/gbm/dri_gbm.so" /usr/lib/gbm/dri_gbm.so 755
    entry "$gp/share/libdrm/amdgpu.ids" /usr/share/libdrm/amdgpu.ids 644
    entry "$gl_dir/polaris-wl-gl" /bin/polaris-wl-gl 755
    for f in render-test drm-test egl-test dmabuf-test; do
        entry "$gfx_dir/$f" "/bin/$f" 755
    done
    entry "$gfx_dir/egl-test" /bin/egl-peer 4755
    printf "uid=1001\ngid=1001\n"
    python3 scripts/polaris-notices.py "$gfx_dir" "$gl_dir"
} >"$gl_dir/gl-sway.toml"
