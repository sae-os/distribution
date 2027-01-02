# Aquamarine, the backend library of Hyprland, with a native SaeOS backend.
HYPR_SRC := sources/ports/hypr
HYPR_DIR := target/hypr
HYPR_QEMU := -m 2G -smp 4 -vga std -nic none $(MULTI_GPU_A_DEVICE)
HYPR_TEST = INITRAMFS=$(HYPR_DIR)/test/image.cpio ./scripts/run-qemu-test.sh

.PHONY: hypr-ports hypr-test-image hypr-test
hypr-ports: cxx-port polaris-gl-sway-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(HYPR_SRC)/build.sh $(C_SDK) $(C_PORTS)/distfiles $(CXX_DIR)/stage $(GL_DESKTOP_DIR)/sysroot $(HYPR_DIR)

hypr-test-image: hypr-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(HYPR_SRC)/test/build.sh $(C_SDK) $(CXX_DIR)/stage $(HYPR_DIR) $(HYPR_DIR)/test
	$(MKINITRAMFS) build $(HYPR_DIR)/test/image.toml -o $(HYPR_DIR)/test/image.cpio

# The last run changes the outputs from the host, for which QEMU needs its
# D-Bus display.
hypr-test: hypr-test-image
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),$(DESKTOP_FEATURES),user-test'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),$(DESKTOP_FEATURES),user-test'
	CMDLINE='init=/test/run -- library direct frames rounds switches revoked' \
	QEMU_TEST_EXPECT='aq-test: all PASS' $(HYPR_TEST) $(BIOS_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- frames switches' \
	QEMU_TEST_EXPECT='aq-test: all PASS' $(HYPR_TEST) $(UEFI_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- input' \
	QEMU_TEST_KEY_STEPS="$$(printf '%s\n' 'aq-demo: first frame|a mouse_move:10:20 mouse_button:1 mouse_button:0 ctrl-alt-f2' 'aq-demo: inactive|ctrl-alt-f1' 'aq-demo: active|c esc')" \
	QEMU_TEST_EXPECT="$$(printf '%s\n' 'aq-demo: key 30 up' 'button 0x110 down at 522,404' 'aq-demo: key 29 up' 'aq-demo: key 46 down' 'aq-test: all PASS')" \
		$(HYPR_TEST) $(BIOS_TEST_IMAGE) $(HYPR_QEMU)
	CMDLINE='init=/test/run -- changes' QEMU_TEST_DISPLAY=dbus \
	QEMU_TEST_DBUS_RESIZE="$$(printf '%s\n' 'aq-demo: first frame|1 1152 864' 'SAEOS-1 is 1152x864|2 800 600' 'SAEOS-2 is|2 0 0')" \
	QEMU_TEST_SCREENDUMPS='aq-demo: 300 frames|$(abspath $(HYPR_DIR)/test/screen.ppm)|saeos-gpu-a|0' \
	QEMU_TEST_POSTCHECK='head -c 15 $(HYPR_DIR)/test/screen.ppm | grep -qa "1152 864"' \
	QEMU_TEST_EXPECT="$$(printf '%s\n' 'aq-demo: SAEOS-2 is gone' 'aq-test: all PASS')" \
	INITRAMFS=$(HYPR_DIR)/test/image.cpio dbus-run-session -- ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) $(HYPR_QEMU),max_outputs=2

# Lab only: aq-demo next to Sway and the Vulkan tools.
.PHONY: polaris-hypr-iso
polaris-hypr-iso: polaris-vulkan-sway-iso hypr-test-image
	cat $(DESKTOP_DIR)/sway.cpio $(GL_DESKTOP_DIR)/gl-overlay.cpio $(VULKAN_DIR)/vk.cpio $(HYPR_DIR)/test/image.cpio | gzip -6 > $(HYPR_DIR)/hypr.gz
	CMDLINE='loglevel=info saeos.amdgpu=desktop' ./scripts/make-iso.sh $(call kernel-file,bios,dev) $(call kernel-file,uefi,dev) $(HYPR_DIR)/hypr.gz $(HYPR_DIR)/hypr.iso

# Hyprland with hyprctl and grim. It needs a GPU with OpenGL ES 3.2. Without one,
# QEMU only checks that it loads and accepts the config of the image.
HYPRLAND_DIR := target/hyprland
HYPRLAND_SHARE := $(HYPRLAND_DIR)/sysroot/usr/share/hypr
.PHONY: hyprland-ports hyprland-wallpaper hyprland-test polaris-hyprland-iso
hyprland-ports: hypr-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(HYPR_SRC)/hyprland.sh $(C_SDK) $(C_PORTS)/distfiles $(CXX_DIR)/stage $(HYPR_DIR) $(HYPRLAND_DIR)

# The original is slow to decode and too large for the initramfs-only CD.
hyprland-wallpaper: hyprland-ports
	magick $(HYPRLAND_SHARE)/wall1.png -resize '1280x720^' -strip $(HYPRLAND_DIR)/wall1.png

# $1: output, $2: options for the images that come before it
define hyprland-image
	mkdir -p $(HYPRLAND_DIR)/$1
	python3 $(HYPR_SRC)/image.py $2 \
		--file $(HYPR_SRC)/hyprland.lua=/etc/xdg/hypr/hyprland.lua \
		--file $(HYPRLAND_DIR)/wall1.png=/usr/share/hypr/wall1.png \
		--file $(HYPRLAND_SHARE)/lockdead.png=/usr/share/hypr/lockdead.png \
		--file $(HYPRLAND_SHARE)/lockdead2.png=/usr/share/hypr/lockdead2.png \
		$(CXX_DIR)/stage $(HYPRLAND_DIR)/sysroot $(HYPRLAND_DIR)/$1 Hyprland start-hyprland hyprctl grim
	$(MKINITRAMFS) build $(HYPRLAND_DIR)/$1/image.toml -o $(HYPRLAND_DIR)/$1/image.cpio
endef

hyprland-test: hyprland-wallpaper hypr-test-image initramfs-sway-test
	$(call hyprland-image,test,--base $(DESKTOP_DIR)/sway.cpio --base $(HYPR_DIR)/test/image.cpio)
	cat $(DESKTOP_DIR)/sway.cpio $(HYPR_DIR)/test/image.cpio $(HYPRLAND_DIR)/test/image.cpio > $(HYPRLAND_DIR)/test/all.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),$(DESKTOP_FEATURES),user-test'
	CMDLINE='init=/test/run -- hyprland' INITRAMFS=$(HYPRLAND_DIR)/test/all.cpio \
	QEMU_TEST_EXPECT="$$(printf '%s\n' 'config ok' 'aq-test: all PASS')" \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) $(HYPR_QEMU)

# The VirGL render node of a VirtIO GPU, by itself and with Hyprland. The GPU of
# the host draws, through its render node. There is no window.
VIRGL_DIR := target/virgl
VIRGL_QEMU := -cpu host -smp 4 -m 2G -nic none $(DEV_RNG)
# The card of virt-manager. The text console moves from its VGA to its scanout.
VIRGL_VGA := -vga none -device virtio-vga-gl
# $1: kernel, $2: init and its arguments, $3: a line that QEMU must print, $4: GPUs
define virgl-run
	CMDLINE='init=$2' QEMU_TEST_EXPECT='$3' QEMU_TEST_DISPLAY=dbus,gl=core \
		dbus-run-session -- ./scripts/run-qemu-test.sh $1 $(VIRGL_QEMU) $4
endef

.PHONY: virgl-test hyprland-virgl-test
virgl-test: polaris-gl-sway-ports
	mkdir -p $(VIRGL_DIR)
	$(C_SDK)/saeos-cc -O2 -Wall -Werror -I$(GL_DESKTOP_DIR)/sysroot/usr/include -I$(GL_DESKTOP_DIR)/sysroot/usr/include/libdrm scripts/virgl-test.c -o $(VIRGL_DIR)/virgl-test
	$(MKINITRAMFS) build scripts/virgl-test.toml -o $(VIRGL_DIR)/test.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test,virtio-gpu-virgl'
	INITRAMFS=$(VIRGL_DIR)/test.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/bin/virgl-test,virgl-test: PASS,$(VIRGL_GPU))

# The same with host memory and Vulkan, which QEMU must be told to offer.
VENUS_DIR := target/venus
VENUS_OPTIONS := $(COMMA)blob=on$(COMMA)venus=on$(COMMA)hostmem=
VENUS_GPU = $(subst -gl-pci,-gl-pci$(VENUS_OPTIONS)$1,$(VIRGL_GPU))
VENUS_VGA = $(VIRGL_VGA)$(VENUS_OPTIONS)$1

.PHONY: venus-test
# Kernels for BIOS and UEFI, large and small windows, and one CPU.
venus-test: polaris-gl-sway-ports
	mkdir -p $(VENUS_DIR)
	$(C_SDK)/saeos-cc -O2 -Wall -Werror -I$(GL_DESKTOP_DIR)/sysroot/usr/include -I$(GL_DESKTOP_DIR)/sysroot/usr/include/libdrm scripts/venus-test.c -o $(VENUS_DIR)/venus-test
	$(MKINITRAMFS) build scripts/venus-test.toml -o $(VENUS_DIR)/test.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test,virtio-gpu-virgl'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test,virtio-gpu-virgl'
	INITRAMFS=$(VENUS_DIR)/test.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/bin/venus-test -- 256 10,venus-test: PASS,$(call VENUS_GPU,256M))
	INITRAMFS=$(VENUS_DIR)/test.cpio $(call virgl-run,$(UEFI_TEST_IMAGE),/bin/venus-test -- 8192 5,venus-test: PASS,$(call VENUS_VGA,8G))
	INITRAMFS=$(VENUS_DIR)/test.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/bin/venus-test -- 32 10,venus-test: PASS,$(call VENUS_GPU,32M) -smp 1)

# The same for the host's own driver, which works for AMD GPUs so far.
NATIVE_DIR := target/native
NATIVE_OPTIONS := $(COMMA)blob=on$(COMMA)drm_native_context=on$(COMMA)hostmem=
NATIVE_GPU = $(subst -gl-pci,-gl-pci$(NATIVE_OPTIONS)$1,$(VIRGL_GPU))
NATIVE_VGA = $(VIRGL_VGA)$(NATIVE_OPTIONS)$1

.PHONY: native-test
native-test: polaris-gl-sway-ports
	mkdir -p $(NATIVE_DIR)
	$(C_SDK)/saeos-cc -O2 -Wall -Werror -I$(GL_DESKTOP_DIR)/sysroot/usr/include -I$(GL_DESKTOP_DIR)/sysroot/usr/include/libdrm scripts/native-test.c -o $(NATIVE_DIR)/native-test
	$(MKINITRAMFS) build scripts/native-test.toml -o $(NATIVE_DIR)/test.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test,virtio-gpu-virgl'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test,virtio-gpu-virgl'
	INITRAMFS=$(NATIVE_DIR)/test.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/bin/native-test -- 256 10,native-test: PASS,$(call NATIVE_GPU,256M))
	INITRAMFS=$(NATIVE_DIR)/test.cpio $(call virgl-run,$(UEFI_TEST_IMAGE),/bin/native-test -- 8192 5,native-test: PASS,$(call NATIVE_VGA,8G))
	INITRAMFS=$(NATIVE_DIR)/test.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/bin/native-test -- 32 10 venus,native-test: PASS,$(call NATIVE_GPU,32M$(COMMA)venus=on) -smp 1)

# Vulkan programs without a window, on Mesa.
VENUS_VULKAN = INITRAMFS=$(VENUS_DIR)/vulkan/image.cpio $(call virgl-run,$1,$2,$3,$4)
.PHONY: venus-vulkan-test
venus-vulkan-test: cxx-port polaris-vulkan-ports
	bash scripts/venus-image.sh $(VULKAN_DIR) $(C_SDK) $(CXX_DIR)/stage $(VENUS_DIR)/vulkan
	$(MKINITRAMFS) build $(VENUS_DIR)/vulkan/image.toml -o $(VENUS_DIR)/vulkan/image.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test,virtio-gpu-virgl'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test,virtio-gpu-virgl'
	$(call VENUS_VULKAN,$(BIOS_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call VENUS_GPU,256M))
	$(call VENUS_VULKAN,$(UEFI_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call VENUS_VGA,8G))
	$(call VENUS_VULKAN,$(BIOS_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call VENUS_GPU,256M) -smp 1)
	$(call VENUS_VULKAN,$(BIOS_TEST_IMAGE),/bin/fence-test,fence-test: PASS,$(call VENUS_GPU,256M))
	$(call VENUS_VULKAN,$(UEFI_TEST_IMAGE),/bin/fence-test,fence-test: PASS,$(call VENUS_VGA,256M) -smp 1)

# The same with the host's own driver, and OpenGL. Whoever asks for VirGL still
# gets it.
NATIVE_MESA = INITRAMFS=$(NATIVE_DIR)/mesa/image.cpio $(call virgl-run,$1,$2,$3,$4)
.PHONY: native-mesa-test
native-mesa-test: cxx-port polaris-vulkan-ports
	bash scripts/native-image.sh $(GRAPHICS_DIR) $(VULKAN_DIR) $(C_SDK) $(CXX_DIR)/stage $(NATIVE_DIR)/mesa
	$(MKINITRAMFS) build $(NATIVE_DIR)/mesa/gl/image.toml -o $(NATIVE_DIR)/mesa/gl/image.cpio
	$(MKINITRAMFS) build $(NATIVE_DIR)/mesa/vulkan/image.toml -o $(NATIVE_DIR)/mesa/vulkan/image.cpio
	cat $(NATIVE_DIR)/mesa/gl/image.cpio $(NATIVE_DIR)/mesa/vulkan/image.cpio > $(NATIVE_DIR)/mesa/image.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test,virtio-gpu-virgl'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test,virtio-gpu-virgl'
	$(call NATIVE_MESA,$(BIOS_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call NATIVE_GPU,256M))
	$(call NATIVE_MESA,$(UEFI_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call NATIVE_VGA,8G))
	$(call NATIVE_MESA,$(BIOS_TEST_IMAGE),/bin/vk-test -- 20,STAGE11 Vulkan PASS cycles=20,$(call NATIVE_GPU,256M) -smp 1)
	$(call NATIVE_MESA,$(BIOS_TEST_IMAGE),/bin/queue-test,queue-test: PASS,$(call NATIVE_GPU,256M))
	$(call NATIVE_MESA,$(UEFI_TEST_IMAGE),/bin/queue-test,queue-test: PASS,$(call NATIVE_VGA,8G) -smp 1)
	$(call NATIVE_MESA,$(BIOS_TEST_IMAGE),/bin/egl-test -- 100,polaris-egl-test PASS cycles=100,$(call NATIVE_GPU,256M))
	$(call NATIVE_MESA,$(BIOS_TEST_IMAGE),/bin/egl-test -- 20 virtio_gpu,polaris-egl-test PASS cycles=20,$(call NATIVE_GPU,256M))
	$(call NATIVE_MESA,$(UEFI_TEST_IMAGE),/bin/egl-test -- 20 virtio_gpu,polaris-egl-test PASS cycles=20,$(VIRGL_VGA))

.PHONY: hyprland-virgl-image
hyprland-virgl-image: hyprland-wallpaper hypr-test-image initramfs-sway-test
	bash scripts/polaris-wl-gl.sh $(GL_DESKTOP_DIR) $(C_SDK)
	$(call hyprland-image,virgl,--base $(DESKTOP_DIR)/sway.cpio --base $(HYPR_DIR)/test/image.cpio --exec $(GL_DESKTOP_DIR)/polaris-wl-gl=/bin/polaris-wl-gl)
	cat $(DESKTOP_DIR)/sway.cpio $(HYPR_DIR)/test/image.cpio $(HYPRLAND_DIR)/virgl/image.cpio > $(HYPRLAND_DIR)/virgl/all.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),$(DESKTOP_FEATURES),user-test,virtio-gpu-virgl'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),$(DESKTOP_FEATURES),user-test,virtio-gpu-virgl'

hyprland-virgl-test: hyprland-virgl-image
	INITRAMFS=$(HYPRLAND_DIR)/virgl/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- direct frames rounds switches revoked session,aq-test: all PASS,$(VIRGL_GPU))
	INITRAMFS=$(HYPRLAND_DIR)/virgl/all.cpio $(call virgl-run,$(UEFI_TEST_IMAGE),/test/run -- session,aq-test: all PASS,$(VIRGL_VGA))
	INITRAMFS=$(HYPRLAND_DIR)/virgl/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- crash,aq-test: all PASS,$(VIRGL_GPU))
	INITRAMFS=$(HYPRLAND_DIR)/virgl/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- direct rounds session,aq-test: all PASS,$(call VENUS_GPU,256M))

# vkcube in Hyprland, which itself draws with OpenGL. A picture of the last run
# stays in $(VENUS_DIR)/cube.png.
# $1: name of the picture
empty-picture = rm -f $(VENUS_DIR)/$1.png && truncate -s 8M $(VENUS_DIR)/$1.png
PICTURE_DISK = -drive file=$(VENUS_DIR)/$1.png$(COMMA)format=raw$(COMMA)if=none$(COMMA)id=picture -device virtio-blk-pci$(COMMA)drive=picture$(COMMA)disable-legacy=on
VENUS_USR := $(VULKAN_DIR)/sysroot/usr
.PHONY: hyprland-venus-image hyprland-venus-test
hyprland-venus-image: hyprland-virgl-image polaris-vulkan-ports
	mkdir -p $(VENUS_DIR)/cube
	python3 $(HYPR_SRC)/image.py --base $(HYPRLAND_DIR)/virgl/all.cpio \
		--exec $(VULKAN_DIR)/vkcube=/bin/vkcube \
		--exec $(VENUS_USR)/lib/libvulkan.so.1=/usr/lib/libvulkan.so.1 \
		--exec $(VENUS_USR)/lib/libvulkan_virtio.so=/usr/lib/libvulkan_virtio.so \
		--exec $(VENUS_USR)/lib/libvulkan_radeon.so=/usr/lib/libvulkan_radeon.so \
		--file $(VENUS_USR)/share/vulkan/icd.d/virtio_icd.x86_64.json=/usr/share/vulkan/icd.d/virtio.json \
		--file $(VENUS_USR)/share/vulkan/icd.d/radeon_icd.x86_64.json=/usr/share/vulkan/icd.d/radeon.json \
		$(CXX_DIR)/stage $(VULKAN_DIR)/sysroot $(VENUS_DIR)/cube
	$(MKINITRAMFS) build $(VENUS_DIR)/cube/image.toml -o $(VENUS_DIR)/cube/image.cpio
	cat $(HYPRLAND_DIR)/virgl/all.cpio $(VENUS_DIR)/cube/image.cpio > $(VENUS_DIR)/cube/all.cpio

hyprland-venus-test: hyprland-venus-image
	$(call empty-picture,cube)
	INITRAMFS=$(VENUS_DIR)/cube/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- vulkan,aq-test: all PASS,$(call VENUS_GPU,256M))
	INITRAMFS=$(VENUS_DIR)/cube/all.cpio $(call virgl-run,$(UEFI_TEST_IMAGE),/test/run -- vulkan,aq-test: all PASS,$(call VENUS_VGA,1G) $(call PICTURE_DISK,cube))

.PHONY: hyprland-native-test
hyprland-native-test: hyprland-venus-image
	$(call empty-picture,native)
	INITRAMFS=$(VENUS_DIR)/cube/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- direct frames rounds switches revoked session,aq-test: all PASS,$(call NATIVE_GPU,256M))
	INITRAMFS=$(VENUS_DIR)/cube/all.cpio $(call virgl-run,$(BIOS_TEST_IMAGE),/test/run -- vulkan-native,aq-test: all PASS,$(call NATIVE_GPU,256M) -smp 1)
	INITRAMFS=$(VENUS_DIR)/cube/all.cpio $(call virgl-run,$(UEFI_TEST_IMAGE),/test/run -- vulkan-native,aq-test: all PASS,$(call NATIVE_VGA,1G$(COMMA)xres=1366$(COMMA)yres=768) $(call PICTURE_DISK,native))

# Lab only. Page faults are much slower in the debug kernel, and with them the
# start of Hyprland.
polaris-hyprland-iso: polaris-gl-sway-iso hyprland-wallpaper
	+$(KERNEL_MAKE) bios PROFILE=$(DEV_KERNEL_PROFILE) FEATURES='$(FEATURES),amdgpu,iommu'
	+$(KERNEL_MAKE) uefi PROFILE=$(DEV_KERNEL_PROFILE) FEATURES='$(FEATURES),amdgpu,iommu'
	$(call hyprland-image,overlay,--base $(DESKTOP_DIR)/sway.cpio --base $(GL_DESKTOP_DIR)/gl-overlay.cpio)
	cat $(DESKTOP_DIR)/sway.cpio $(GL_DESKTOP_DIR)/gl-overlay.cpio $(HYPRLAND_DIR)/overlay/image.cpio | gzip -9 > $(HYPRLAND_DIR)/hyprland.gz
	CMDLINE='loglevel=info saeos.amdgpu=desktop' ./scripts/make-iso.sh $(call kernel-file,bios,$(DEV_KERNEL_PROFILE)) $(call kernel-file,uefi,$(DEV_KERNEL_PROFILE)) $(HYPRLAND_DIR)/hyprland.gz $(HYPRLAND_DIR)/hyprland.iso
