define storage_roundtrip
	rm -f target/storage-test.img
	truncate -s 64M target/storage-test.img
	mkfs.ext2 -F -b 4096 -q target/storage-test.img
	INITRAMFS=$(INITRAMFS_TEST_IMAGE) CMDLINE='init=/test/bin/usertest -- storage-write /dev/vda' QEMU_TEST_TIMEOUT=60 QEMU_TEST_EXPECT='usertest: storage-write PASS' ./scripts/run-qemu-test.sh $(1) -m 2G -smp 4 -nic none -drive file=target/storage-test.img,format=raw,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on,num-queues=4
	e2fsck -f -n target/storage-test.img
	INITRAMFS=$(INITRAMFS_TEST_IMAGE) CMDLINE='init=/test/bin/usertest -- storage-verify /dev/vda' QEMU_TEST_TIMEOUT=60 QEMU_TEST_EXPECT='usertest: storage-verify PASS' ./scripts/run-qemu-test.sh $(1) -m 2G -smp 4 -nic none -drive file=target/storage-test.img,format=raw,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on,num-queues=4
	e2fsck -f -n target/storage-test.img
	rm -f target/storage-test.img
endef

storage-test: initramfs-test
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test'
	$(call storage_roundtrip,$(BIOS_TEST_IMAGE))
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test'
	$(call storage_roundtrip,$(UEFI_TEST_IMAGE))

storage-bench: initramfs-test
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test'
	rm -f target/storage-bench.img
	truncate -s 128M target/storage-bench.img
	mkfs.ext2 -F -b 4096 -q target/storage-bench.img
	INITRAMFS=$(INITRAMFS_TEST_IMAGE) CMDLINE='init=/test/bin/usertest -- storage-bench /dev/vda' QEMU_TEST_TIMEOUT=120 QEMU_TEST_EXPECT='usertest: storage-bench PASS' ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 2G -smp 4 -nic none -drive file=target/storage-bench.img,format=raw,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on
	e2fsck -f -n target/storage-bench.img
	rm -f target/storage-bench.img

.PHONY: iso9660-test
iso9660-test: userspace
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test'
	$(MKINITRAMFS) build scripts/iso-test-initramfs.toml -o target/iso9660-test.cpio
	mkdir -p target/iso9660-test/SAEOS
	python3 -c 'import sys; sys.stdout.buffer.write(bytes(i % 251 for i in range(8192)))' > target/iso9660-test/SAEOS/ROOT.SQF
	xorriso -as mkisofs -quiet -iso-level 3 -R -J -o target/iso9660-test.iso target/iso9660-test
	INITRAMFS=target/iso9660-test.cpio CMDLINE='saeos.iso-test init=/bin/hello' QEMU_TEST_EXPECT='iso9660: verified 8192 bytes from vda' ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 2G -nic none -drive file=target/iso9660-test.iso,format=raw,readonly=on,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on

.PHONY: squashfs-test
squashfs-test: userspace dynamic-sdk
	mkdir -p target/squash-test/root/bin target/squash-test/iso/SAEOS
	mkdir -p target/squash-test/root/lib target/squash-test/root/usr
	python3 -c 'from random import Random; r=Random(7); f=open("target/squash-test/root/usr/large","wb"); [f.write(r.randbytes(1048576)) for _ in range(33)]; f.write(b"LIVE")'
	cp $(DYN_LIB)/libc.so.1 $(DYN_LIB)/ld-saeos-x86_64.so.1 target/squash-test/root/lib/
	$(DYN_CC) -pie -fPIE scripts/live-test.c -o target/squash-test/root/bin/live-hello
	printf %s test-live > target/squash-test/iso/SAEOS/MEDIA.ID
	python3 -c 'from pathlib import Path; d=Path("target/squash-test/root/bin"); (d/"data").write_bytes(bytes(i % 251 for i in range(300000))); [(d/f"entry-{i:04}").touch() for i in range(600)]'
	ln -sfn bin/data target/squash-test/root/payload
	mksquashfs target/squash-test/root target/squash-test/iso/SAEOS/ROOT.SQF -comp gzip -b 128K -no-fragments -no-xattrs -no-exports -noappend -quiet
	test "$$(stat -c %s target/squash-test/iso/SAEOS/ROOT.SQF)" -gt 33554432
	xorriso -as mkisofs -quiet -iso-level 3 -R -J -o target/squash-test.iso target/squash-test/iso
	SAEOS_TEST_ISO=$(abspath target/squash-test.iso) cargo test -p host-tests squashfs_on_iso -- --ignored
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),usb-storage,usb-keyboard,usb-mouse,user-test'
	$(MKINITRAMFS) build scripts/iso-test-initramfs.toml -o target/squash-test.cpio
	INITRAMFS=target/squash-test.cpio CMDLINE='saeos.live=test-live init=/bin/live-hello' QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 2G -smp 2 -nic none -drive file=target/squash-test.iso,format=raw,readonly=on,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on
	# The page cache cannot hold the large file here.
	INITRAMFS=target/squash-test.cpio CMDLINE='saeos.live=test-live init=/bin/live-hello' QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 96M -smp 2 -nic none -drive file=target/squash-test.iso,format=raw,readonly=on,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on

.PHONY: live-cd-test
live-cd-test: squashfs-test
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),usb-storage,usb-keyboard,usb-mouse,user-test'
	LIVE_ROOTFS=target/squash-test/iso/SAEOS/ROOT.SQF CMDLINE='init=/bin/live-hello' ./scripts/make-iso.sh target/$(BIOS_TARGET)/debug/$(KERNEL) target/$(UEFI_TARGET)/debug/$(KERNEL).efi target/squash-test.cpio target/live-test.iso
	ISO_FIRMWARE=bios ISO_MEDIUM=cdrom QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -m 2G -smp 2
	ISO_FIRMWARE=uefi ISO_MEDIUM=cdrom QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -m 2G -smp 2

.PHONY: live-usb-test
live-usb-test: live-cd-test
	ISO_FIRMWARE=bios ISO_MEDIUM=usb QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -m 2G -smp 2 -device usb-kbd -device usb-mouse
	ISO_FIRMWARE=uefi ISO_MEDIUM=usb QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -m 2G -smp 2 -device usb-kbd -device usb-mouse

# The Polaris lab uses Q35, whose optical drive is on the AHCI controller.
.PHONY: live-q35-test
live-q35-test: live-cd-test
	ISO_FIRMWARE=bios ISO_MEDIUM=cdrom QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -machine q35 -m 2G -smp 2
	ISO_FIRMWARE=uefi ISO_MEDIUM=cdrom QEMU_TEST_EXPECT='live: dynamic executable and libc loaded from SquashFS' ./scripts/run-qemu-test.sh ./scripts/runner-iso.sh target/live-test.iso $(ACCEL_ARGS) -machine q35 -m 2G -smp 2
