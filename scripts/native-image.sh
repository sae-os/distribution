#!/usr/bin/env bash
# Build the tests of the host's own driver and write the manifest of their image.
# usage: native-image.sh <graphics> <vulkan> <c-sdk> <c++-stage> <out>
set -euo pipefail
graphics=$(realpath "$1")/sysroot
vulkan=$(realpath "$2")/sysroot
export SAEOS_SDK=$(realpath "$3")
stage=$(realpath "$4")
out=$(realpath -m "$5")
cc=sources/ports/wayland/saeos-meson-cc
icd=share/vulkan/icd.d
mkdir -p "$out/gl" "$out/vulkan"
for shader in vert frag; do
    glslangValidator -V "shaders/polaris/offscreen.$shader" --vn "$shader" -o "$out/$shader.h"
done
export SAEOS_SYSROOT=$vulkan
"$cc" -O2 -Wall -Werror -DDRIVER=VK_DRIVER_ID_MESA_RADV -I"$out" scripts/polaris-vulkan-test.c \
    -lvulkan -o "$out/vk-test"
"$cc" -O2 -Wall -Werror scripts/native-vulkan-test.c -lvulkan -o "$out/queue-test"
# The Mesa with VirGL is another build than the one with Vulkan.
SAEOS_SYSROOT=$graphics "$cc" -O2 -Wall -Werror -DNATIVE scripts/polaris-egl-test.c \
    -lEGL -lGLESv2 -o "$out/egl-test"
python3 sources/ports/hypr/image.py --exec "$out/egl-test=/bin/egl-test" \
    "$stage" "$graphics" "$out/gl"
python3 sources/ports/hypr/image.py \
    --exec "$vulkan/usr/lib/libvulkan_radeon.so=/usr/lib/libvulkan_radeon.so" \
    --file "$vulkan/usr/$icd/radeon_icd.x86_64.json=/usr/$icd/radeon.json" \
    --exec "$out/queue-test=/bin/queue-test" --exec "$out/vk-test=/bin/vk-test" \
    "$stage" "$vulkan" "$out/vulkan"
for library in ld-saeos-x86_64.so.1 libc.so.1; do
    printf '\n[[file]]\nsource = "%s"\ntarget = "/lib/%s"\nmode = 0o755\n' "$SAEOS_SDK/lib/$library" "$library"
done >> "$out/vulkan/image.toml"
