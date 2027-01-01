#!/usr/bin/env bash
# Build the Stage 11 overlay manifest: Vulkan loader, drivers for the RX 570 and QEMU, tools, tests and notices.
set -euo pipefail
R=$(realpath "$1")
export SAEOS_SDK=$(realpath "$2") SAEOS_SYSROOT="$R/sysroot"
p=$SAEOS_SYSROOT/usr
cc=sources/ports/wayland/saeos-meson-cc
for stage in vert frag; do
    glslangValidator -V "shaders/polaris/offscreen.$stage" --vn "$stage" -o "$R/$stage.h"
done
"$cc" -O2 -Wall -Werror -I"$R" scripts/polaris-vulkan-test.c -lvulkan -o "$R/vk-test"
"$cc" -O2 -Wall -Werror -I"$p/include/libdrm" scripts/polaris-sync-test.c -ldrm -o "$R/sync-test"
"$cc" -O2 -Wall -Werror -I"$p/include/libdrm" scripts/polaris-implicit-test.c -ldrm_amdgpu -ldrm -o "$R/implicit-test"
"$cc" -O2 -Wall -Werror -I"$p/include/libdrm" scripts/polaris-fence-test.c -ldrm -o "$R/fence-test"
entry() {
    printf '[[file]]\nsource="%s"\ntarget="%s"\nmode=0o%s\n' "$1" "$2" "$3"
}
{
    for f in libvulkan.so.1 libvulkan_radeon.so libvulkan_virtio.so; do
        llvm-strip -o "$R/$f" "$p/lib/$f"
        entry "$R/$f" "/usr/lib/$f" 755
    done
    for f in radeon virtio; do
        entry "$p/share/vulkan/icd.d/${f}_icd.x86_64.json" "/usr/share/vulkan/icd.d/$f.json" 644
    done
    for f in vk-test sync-test implicit-test fence-test vulkaninfo vkcube; do
        entry "$R/$f" "/bin/$f" 755
    done
    entry "$R/vk-test" /bin/vk-peer 4755
    printf 'uid=1001\ngid=1001\n'
    for f in Vulkan-{Loader,Tools}/LICENSE.txt Vulkan-Headers/LICENSE.md Vulkan-Headers/LICENSES/{Apache-2.0,MIT}.txt volk/LICENSE.md; do
        test -s "$R/$f"
        entry "$R/$f" "/usr/share/licenses/$f" 644
    done
    python3 - "$R" <<'PY'
import runpy
import sys
from pathlib import Path
helper = runpy.run_path("scripts/polaris-notices.py")
root = Path(sys.argv[1])
for project in ("Vulkan-Tools", "Vulkan-Loader"):
    out = root / (project + "-notices.txt")
    helper["collect"](root / project, ["**/*"], out)
    helper["entry"](out, project + "/NOTICES")
PY
} >"$R/vk.toml"
