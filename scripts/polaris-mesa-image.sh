#!/usr/bin/env bash
set -euo pipefail
out=$(realpath "$1")
sdk=$(realpath "$2")
p=$out/sysroot/usr
cc=("$sdk/saeos-cc" -O2 -Wall -Werror)
"${cc[@]}" scripts/polaris-render-test.c -o "$out/render-test"
"${cc[@]}" -pie -I"$p/include" -I"$p/include/libdrm" scripts/polaris-libdrm-test.c \
    -L"$p/lib" -ldrm_amdgpu -ldrm -o "$out/drm-test"
"${cc[@]}" -pie -I"$p/include" scripts/polaris-egl-test.c -L"$p/lib" \
    -lEGL -lGLESv2 -o "$out/egl-test"
"${cc[@]}" -pie -I"$p/include" -I"$p/include/libdrm" scripts/polaris-dmabuf-test.c \
    -L"$p/lib" -lgbm -lEGL -lGLESv2 -ldrm -ldrm_amdgpu -Wl,-rpath,/usr/lib -o "$out/dmabuf-test"
mkdir -p "$out/stripped/gbm"
entry() {
    printf '[[file]]\nsource="%s"\ntarget="%s"\nmode=0o%s\n' "$(realpath -e "$1")" "$2" "$3"
}
{
    for f in libdrm.so.2 libdrm_amdgpu.so.1 libgbm.so.1 libgallium-25.0.7.so libEGL.so.1 libGLESv2.so.2 libz.so.1 libwayland-client.so.0 libwayland-server.so.0 libwayland-egl.so.1; do
        llvm-strip -o "$out/stripped/$f" "$p/lib/$f"
        entry "$out/stripped/$f" "/usr/lib/$f" 755
    done
    llvm-strip -o "$out/stripped/gbm/dri_gbm.so" "$p/lib/gbm/dri_gbm.so"
    entry "$out/stripped/gbm/dri_gbm.so" "/usr/lib/gbm/dri_gbm.so" 755
    for f in render-test drm-test egl-test dmabuf-test; do
        entry "$out/$f" "/bin/$f" 755
    done
    # A second unprivileged effective UID for the diskless isolation test.
    entry "$out/egl-test" /bin/egl-peer 4755
    printf "uid=1001\ngid=1001\n"
    entry "$p/share/libdrm/amdgpu.ids" /usr/share/libdrm/amdgpu.ids 644
    python3 scripts/polaris-notices.py "$out"
} >"$out/mesa.toml"
