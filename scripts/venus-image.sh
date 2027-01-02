#!/usr/bin/env bash
# Build the Vulkan tests for QEMU and write the manifest of their image.
# usage: venus-image.sh <vulkan> <c-sdk> <c++-stage> <out>
set -euo pipefail
vulkan=$(realpath "$1")
export SAEOS_SDK=$(realpath "$2") SAEOS_SYSROOT=$vulkan/sysroot
stage=$(realpath "$3")
out=$(realpath -m "$4")
usr=$SAEOS_SYSROOT/usr
cc=sources/ports/wayland/saeos-meson-cc
mkdir -p "$out"
for shader in vert frag; do
    glslangValidator -V "shaders/polaris/offscreen.$shader" --vn "$shader" -o "$out/$shader.h"
done
"$cc" -O2 -Wall -Werror -DDRIVER=VK_DRIVER_ID_MESA_VENUS -I"$out" scripts/polaris-vulkan-test.c -lvulkan -o "$out/vk-test"
"$cc" -O2 -Wall -Werror -I"$usr/include/libdrm" scripts/venus-fence-test.c -lvulkan -o "$out/fence-test"
python3 sources/ports/hypr/image.py \
    --exec "$usr/lib/libvulkan_virtio.so=/usr/lib/libvulkan_virtio.so" \
    --exec "$out/fence-test=/bin/fence-test" \
    --file "$usr/share/vulkan/icd.d/virtio_icd.x86_64.json=/usr/share/vulkan/icd.d/virtio.json" \
    --exec "$out/vk-test=/bin/vk-test" "$stage" "$SAEOS_SYSROOT" "$out"
for library in ld-saeos-x86_64.so.1 libc.so.1; do
    printf '\n[[file]]\nsource = "%s"\ntarget = "/lib/%s"\nmode = 0o755\n' "$SAEOS_SDK/lib/$library" "$library"
done >> "$out/image.toml"
