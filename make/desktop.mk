# Split-console desktop images are opt-in. The serial console remains available
# to the test driver while tty1 and tty2 run independent foreground jobs.
DESKTOP_SRC := sources/ports/desktop
DESKTOP_DIR := target/desktop
DESKTOP_QEMU := $(DEV_RNG) -smp 2 -vga std -nic none $(MULTI_GPU_A_DEVICE)
DESKTOP_FEATURES := rtc,virtio-gpu,gpm

.PHONY: desktop-probe desktop-kernels initramfs-rootless wayland-rootless-test
desktop-kernels:
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),$(DESKTOP_FEATURES)'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),$(DESKTOP_FEATURES)'

desktop-probe: dynamic-sdk
	mkdir -p $(DESKTOP_DIR)
	$(C_SDK)/saeos-cc -Wall -Werror $(DESKTOP_SRC)/probe.c -o $(DESKTOP_DIR)/probe

initramfs-rootless: initramfs-wayland desktop-probe
	python3 scripts/desktop-image.py $(C_PORTS)/initramfs-wayland.cpio $(DESKTOP_DIR)/rootless.cpio --no-groups

DESKTOP_LLVM = SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/llvm/build.sh $(C_SDK) $(C_PORTS)/distfiles $(DESKTOP_DIR)/llvm

.PHONY: sway-fetch sway-ports initramfs-sway initramfs-sway-test
sway-fetch: wayland-fetch
	bash $(DESKTOP_SRC)/fetch.sh $(DESKTOP_DIR)
	$(DESKTOP_LLVM) fetch

sway-ports: sway-fetch wayland-ports
	$(DESKTOP_LLVM) desktop
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(DESKTOP_SRC)/build.sh $(C_SDK) $(C_PORTS) $(DESKTOP_DIR)

initramfs-sway: initramfs-wayland sway-ports
	python3 scripts/desktop-image.py $(C_PORTS)/initramfs-wayland.cpio $(DESKTOP_DIR)/initramfs-sway.cpio --sway

initramfs-sway-test: initramfs-wayland sway-ports desktop-probe
	python3 scripts/desktop-image.py $(C_PORTS)/initramfs-wayland.cpio $(DESKTOP_DIR)/sway.cpio --sway --no-groups

# Diskless lab only. Keep the smoke client and test accounts out of normal images.
.PHONY: polaris-sway-test-iso
polaris-sway-test-iso: polaris-firmware initramfs-sway-test
	+$(KERNEL_MAKE) bios FEATURES='$(FEATURES),amdgpu,iommu'
	+$(KERNEL_MAKE) uefi FEATURES='$(FEATURES),amdgpu,iommu'
	$(C_SDK)/saeos-cc -O2 -Wall -Werror scripts/polaris-display.c -o target/polaris/flip
	printf '[[file]]\nsource="flip"\ntarget="/bin/flip"\nmode=0o755\n' >target/polaris/flip.toml
	$(MKINITRAMFS) build target/polaris/overlay.toml --add-manifest target/polaris/flip.toml -o target/polaris/display.cpio
	cat $(DESKTOP_DIR)/sway.cpio target/polaris/display.cpio >target/polaris/sway.cpio
	CMDLINE='loglevel=info saeos.amdgpu=display' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) target/polaris/sway.cpio target/polaris/sway.iso

# Lab-only RadeonSI offscreen image. The desktop sysroot supplies zlib and expat.
GRAPHICS_DIR := target/graphics
.PHONY: polaris-mesa-ports polaris-mesa-test-iso
polaris-mesa-ports: sway-ports
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/llvm/build.sh $(C_SDK) $(C_PORTS)/distfiles $(GRAPHICS_DIR)/llvm graphics
	SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/graphics/build.sh $(C_SDK) $(C_PORTS)/distfiles $(GRAPHICS_DIR) $(DESKTOP_DIR)/sysroot

polaris-mesa-test-iso: polaris-firmware userspace polaris-mesa-ports
	+$(KERNEL_MAKE) bios FEATURES='$(FEATURES),amdgpu,iommu'
	+$(KERNEL_MAKE) uefi FEATURES='$(FEATURES),amdgpu,iommu'
	bash scripts/polaris-mesa-image.sh $(GRAPHICS_DIR) $(C_SDK)
	$(MKINITRAMFS) build initramfs.toml --add-manifest target/polaris/overlay.toml --add-manifest sources/ports/wayland/wayland-runtime-base.toml --add-manifest $(GRAPHICS_DIR)/mesa.toml -o $(GRAPHICS_DIR)/mesa.cpio
	gzip -6 -c $(GRAPHICS_DIR)/mesa.cpio > $(GRAPHICS_DIR)/mesa.cpio.gz
	CMDLINE='loglevel=info saeos.amdgpu=render' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(GRAPHICS_DIR)/mesa.cpio.gz $(GRAPHICS_DIR)/mesa.iso

# Lab-only GPU-accelerated Sway (GLES2/GBM + zero-copy VRAM scanout + Wayland EGL).
GL_DESKTOP_DIR := target/gl-desktop
.PHONY: polaris-gl-sway-ports polaris-gl-sway-iso
polaris-gl-sway-ports: polaris-mesa-ports
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/graphics/build-gl-desktop.sh $(C_SDK) $(C_PORTS)/distfiles $(DESKTOP_DIR) $(GRAPHICS_DIR) $(GL_DESKTOP_DIR)

polaris-gl-sway-iso: polaris-firmware initramfs-sway-test polaris-gl-sway-ports
	+$(KERNEL_MAKE) bios FEATURES='$(FEATURES),amdgpu,iommu'
	+$(KERNEL_MAKE) uefi FEATURES='$(FEATURES),amdgpu,iommu'
	bash scripts/polaris-gl-sway-image.sh $(GL_DESKTOP_DIR) $(GRAPHICS_DIR) $(C_SDK)
	$(MKINITRAMFS) build target/polaris/overlay.toml --add-manifest $(GL_DESKTOP_DIR)/gl-sway.toml -o $(GL_DESKTOP_DIR)/gl-overlay.cpio
	cat $(DESKTOP_DIR)/sway.cpio $(GL_DESKTOP_DIR)/gl-overlay.cpio | gzip -6 > $(GL_DESKTOP_DIR)/gl-sway.cpio.gz
	CMDLINE='loglevel=info saeos.amdgpu=desktop' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(GL_DESKTOP_DIR)/gl-sway.cpio.gz $(GL_DESKTOP_DIR)/gl-sway.iso

# Keep the Vulkan driver and applications out of the regular Sway image.
VULKAN_DIR := target/vulkan
.PHONY: polaris-vulkan-ports polaris-vulkan-sway-iso
polaris-vulkan-ports: polaris-mesa-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/graphics/build-vulkan.sh $(C_SDK) $(C_PORTS)/distfiles $(GRAPHICS_DIR) $(VULKAN_DIR) $(DESKTOP_DIR)

polaris-vulkan-sway-iso: polaris-gl-sway-iso polaris-vulkan-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash scripts/polaris-vulkan-image.sh $(VULKAN_DIR) $(C_SDK)
	$(MKINITRAMFS) build $(VULKAN_DIR)/vk.toml -o $(VULKAN_DIR)/vk.cpio
	cat $(DESKTOP_DIR)/sway.cpio $(GL_DESKTOP_DIR)/gl-overlay.cpio $(VULKAN_DIR)/vk.cpio | gzip -6 > $(VULKAN_DIR)/vk.gz
	CMDLINE='loglevel=info saeos.amdgpu=desktop' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(VULKAN_DIR)/vk.gz $(VULKAN_DIR)/vk.iso
