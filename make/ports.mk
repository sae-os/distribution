C_SDK := target/saeos-sdk
C_SDK_SRC := sources/c-sdk
C_SDK_GUEST := $(C_SDK_SRC)/manifests/guest-sdk.toml
include make/dynamic.mk
C_PORTS := target/saeos-ports
SAEOS_CLANG ?= clang
SAEOS_AR ?= llvm-ar
SAEOS_NM ?= llvm-nm
MKHEADERS := cargo run --quiet -p mkheaders --

.PHONY: c-sdk c-sdk-test nasm-port make-port nasm-port-test make-port-test c-port-fixture
.PHONY: initramfs-dev native-toolchain dev-tools
headers_install:
	$(MKHEADERS) --output $(C_SDK)/include

headers_check: headers_install
	$(SAEOS_CLANG) -std=c11 -Wall -Wextra -Werror -nostdinc -isystem $(C_SDK)/include \
		-isystem "$$($(SAEOS_CLANG) -print-resource-dir)/include" -c -o /dev/null $(C_SDK_SRC)/tests/headers/headers-check.c

c-sdk: headers_install
	$(USER_CARGO) rustc $(BOOTSTRAP_BUILD) --target-dir target/c-sdk-rust -p libsaeos --features c-sdk --lib --crate-type staticlib
	mkdir -p $(C_SDK)/lib
	install -m 755 $(C_SDK_SRC)/tools/saeos-cc $(C_SDK)/saeos-cc
	cp userspace/user.ld $(C_SDK)/lib/user.ld
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -c $(C_SDK_SRC)/crt/crt1.S -o $(C_SDK)/lib/crt1.o
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -O2 -c $(C_SDK_SRC)/libc/strtold.c -o $(C_SDK)/lib/strtold.o
	cp target/c-sdk-rust/$(RUST_TARGET)/release/liblibsaeos.a $(C_SDK)/lib/libc.a
	$(SAEOS_AR) r $(C_SDK)/lib/libc.a $(C_SDK)/lib/strtold.o
	for lib in m pthread dl rt util; do $(SAEOS_AR) crs $(C_SDK)/lib/lib$$lib.a; done
	$(MKHEADERS) --verify-archive $(C_SDK)/lib/libc.a --nm $(SAEOS_NM)

# Keep the mixed Rust/C build separate from normal userspace artifacts.
.PHONY: c-runtime-test
c-runtime-test:
	CARGO_TARGET_DIR=target/c-runtime-rust $(USER_BUILD) -p usertest --features c-runtime-test
	./scripts/check-user-elf.sh target/c-runtime-rust/$(RUST_TARGET)/release/usertest
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/runtime/runtime-initramfs.toml -o target/c-runtime-rust/initramfs.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),user-test'
	INITRAMFS=target/c-runtime-rust/initramfs.cpio CMDLINE='init=/test/runtime -- c-runtime' QEMU_TEST_EXPECT="$$(printf 'usertest: allocation failure rollback PASS\nusertest: C runtime PASS\nusertest: C exit handlers PASS')" \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 4
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),user-test'
	INITRAMFS=target/c-runtime-rust/initramfs.cpio CMDLINE='init=/test/runtime -- c-runtime' QEMU_TEST_EXPECT="$$(printf 'usertest: allocation failure rollback PASS\nusertest: C runtime PASS\nusertest: C exit handlers PASS')" \
		./scripts/run-qemu-test.sh $(UEFI_TEST_IMAGE) -m 1G -smp 4

native-toolchain: c-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/llvm/build.sh $(C_SDK) $(C_PORTS)/distfiles target/native-toolchain

# Cargo's compiler version alone does not identify our rebuilt static sysroot.
dev-tools: rust-static-port
	RUSTFLAGS="-Cmetadata=$$(cat target/rust-static/ready)" \
	SAEOS_CLANG=$(SAEOS_CLANG) RUSTC=$(CURDIR)/target/rust-static/toolchain/bin/rustc \
		CARGO_PROFILE_RELEASE_LTO=true CARGO_PROFILE_RELEASE_OPT_LEVEL=z \
		CARGO_PROFILE_RELEASE_STRIP=symbols cargo build --release --locked \
		--target-dir target/dev-tools --target $(RUST_TARGET) -p saeos-dev-tools
	@for tool in cc tar sha256sum; do ./scripts/check-user-elf.sh target/dev-tools/$(RUST_TARGET)/release/$$tool || exit; done

# Keep the developer image intact. Append a small benchmark archive to a copy.
PROCESS_BENCH_INITRAMFS ?= $(DEV_INITRAMFS_IMAGE)
PROCESS_BENCH_MODE ?= full
PROCESS_BENCH_RUNS ?= 3
PROCESS_BENCH_SMP ?= 2
PROCESS_BENCH_DIR := target/process-bench
.PHONY: process-bench
process-bench: c-sdk
ifeq ($(PROCESS_BENCH_INITRAMFS),$(DEV_INITRAMFS_IMAGE))
	@test -s "$(PROCESS_BENCH_INITRAMFS)" || $(MAKE) initramfs-dev
endif
	mkdir -p $(PROCESS_BENCH_DIR)
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror \
		$(C_SDK_SRC)/bench/process-bench.c -o $(PROCESS_BENCH_DIR)/process-bench
	./scripts/check-user-elf.sh $(PROCESS_BENCH_DIR)/process-bench
	$(MKINITRAMFS) build $(C_SDK_SRC)/bench/process-bench.toml -o $(PROCESS_BENCH_DIR)/overlay.cpio
	+$(KERNEL_MAKE) bios PROFILE=$(DEV_KERNEL_PROFILE) FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	python3 scripts/process-bench.py --initramfs "$(PROCESS_BENCH_INITRAMFS)" \
		--overlay $(PROCESS_BENCH_DIR)/overlay.cpio --profile $(DEV_KERNEL_PROFILE) \
		--mode $(PROCESS_BENCH_MODE) --runs $(PROCESS_BENCH_RUNS) \
		./scripts/runner-bios-x86_64.sh target/$(BIOS_TARGET)/$(DEV_KERNEL_DIR)/$(KERNEL) \
		-- -m $(DEV_RUN_MEM) -smp $(PROCESS_BENCH_SMP) $(ACCEL_ARGS) -nic none $(QEMU_ARGS)

c-sdk-test: c-sdk headers_check
	mkdir -p $(C_SDK)/tests
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/runtime/smoke.c -o $(C_SDK)/tests/smoke
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/runtime/file-test.c -o $(C_SDK)/tests/file-test
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/runtime/process-test.c -o $(C_SDK)/tests/process-test
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/runtime/thread-test.c -o $(C_SDK)/tests/thread-test
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/runtime/linux-test.c -o $(C_SDK)/tests/linux-test
	./scripts/check-user-elf.sh $(C_SDK)/tests/smoke
	./scripts/check-user-elf.sh $(C_SDK)/tests/file-test
	./scripts/check-user-elf.sh $(C_SDK)/tests/process-test
	./scripts/check-user-elf.sh $(C_SDK)/tests/thread-test
	./scripts/check-user-elf.sh $(C_SDK)/tests/linux-test
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/runtime/test-initramfs.toml --add-manifest $(C_SDK_GUEST) -o $(C_SDK)/tests/initramfs.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	INITRAMFS=$(C_SDK)/tests/initramfs.cpio CMDLINE='init=/test/smoke -- sdk' QEMU_TEST_EXPECT='saeos C SDK: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G
	INITRAMFS=$(C_SDK)/tests/initramfs.cpio CMDLINE='init=/test/files' QEMU_TEST_EXPECT='saeos C files: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G
	INITRAMFS=$(C_SDK)/tests/initramfs.cpio CMDLINE='init=/test/process' QEMU_TEST_EXPECT='saeos C process: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 2
	INITRAMFS=$(C_SDK)/tests/initramfs.cpio CMDLINE='init=/test/thread' QEMU_TEST_EXPECT='saeos C threads: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 4
	INITRAMFS=$(C_SDK)/tests/initramfs.cpio CMDLINE='init=/test/linux -- 2' QEMU_TEST_EXPECT='saeos C linux: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 2

# Signals, from the handler of a program to the return from it.
SIGNAL_TEST_DIR := target/signal-test
SIGNAL_TEST = INITRAMFS=$(SIGNAL_TEST_DIR)/initramfs.cpio CMDLINE='loglevel=3 init=/test/signal' \
	QEMU_TEST_EXPECT='signal-test: all PASS' ./scripts/run-qemu-test.sh
.PHONY: signal-test
signal-test: c-sdk
	mkdir -p $(SIGNAL_TEST_DIR)
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror \
		$(C_SDK_SRC)/tests/runtime/signal-test.c -o $(SIGNAL_TEST_DIR)/signal-test
	./scripts/check-user-elf.sh $(SIGNAL_TEST_DIR)/signal-test
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/runtime/signal-test.toml -o $(SIGNAL_TEST_DIR)/initramfs.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),rtc,user-test'
	$(SIGNAL_TEST) $(BIOS_TEST_IMAGE) -cpu max -m 1G -smp 4
	$(SIGNAL_TEST) $(UEFI_TEST_IMAGE) -cpu max -m 1G -smp 4

# The C library beside fork, threads, links and TCP. QEMU's `cat` is the peer.
LIBC_TEST_DIR := target/libc-test
LIBC_TEST = INITRAMFS=$(LIBC_TEST_DIR)/initramfs.cpio \
	CMDLINE='loglevel=3 $(NET_STATIC) init=/test/libc' QEMU_TEST_TIMEOUT=120 \
	QEMU_TEST_EXPECT='libc-test: all PASS' ./scripts/run-qemu-test.sh
LIBC_TEST_NET := -netdev user,id=saenet,restrict=on,ipv6=off,guestfwd=tcp:10.0.2.100:7-cmd:cat \
	-device e1000,netdev=saenet
.PHONY: libc-test
libc-test: c-sdk
	mkdir -p $(LIBC_TEST_DIR)
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror \
		$(C_SDK_SRC)/tests/runtime/libc-test.c -o $(LIBC_TEST_DIR)/libc-test
	./scripts/check-user-elf.sh $(LIBC_TEST_DIR)/libc-test
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/runtime/libc-test.toml -o $(LIBC_TEST_DIR)/initramfs.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test,e1000'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),rtc,user-test,e1000'
	$(LIBC_TEST) $(BIOS_TEST_IMAGE) -cpu max -m 1G -smp 4 $(LIBC_TEST_NET)
	$(LIBC_TEST) $(BIOS_TEST_IMAGE) -cpu max -m 1G -smp 1 $(LIBC_TEST_NET)
	$(LIBC_TEST) $(UEFI_TEST_IMAGE) -cpu max -m 1G -smp 4 $(LIBC_TEST_NET)

# Shared libunwind, libc++abi and libc++ with exceptions, for C++ ports.
CXX_DIR := target/cxx
CXX_TEST = INITRAMFS=$(CXX_DIR)/test/image.cpio QEMU_TEST_EXPECT='saeos cxx runtime: PASS' ./scripts/run-qemu-test.sh
.PHONY: cxx-port cxx-test
cxx-port: dynamic-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/cxx/build.sh $(C_SDK) $(C_PORTS)/distfiles $(CXX_DIR)

cxx-test: cxx-port
	bash sources/ports/cxx/test/build.sh $(C_SDK) $(CXX_DIR)/stage $(CXX_DIR)/test
	$(MKINITRAMFS) build $(CXX_DIR)/test/image.toml -o $(CXX_DIR)/test/image.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),rtc,user-test'
	CMDLINE='init=/test/unwind-first' $(CXX_TEST) $(BIOS_TEST_IMAGE) -m 1G -smp 4
	CMDLINE='init=/test/libc-first' $(CXX_TEST) $(BIOS_TEST_IMAGE) -m 1G -smp 4
	CMDLINE='init=/test/unwind-first' $(CXX_TEST) $(UEFI_TEST_IMAGE) -m 1G -smp 4

# Rust with its standard library for x86_64-unknown-saeos.
RUST_DIR := target/rust
RUST_CARGO = SAEOS_CLANG=$(SAEOS_CLANG) CARGO_TARGET_DIR=$(RUST_DIR)/$(1) $(RUST_DIR)/toolchain/bin/cargo
RUST_TEST = INITRAMFS=$(RUST_DIR)/test/initramfs.cpio \
	CMDLINE='loglevel=3 $(NET_STATIC) init=/test/rust' QEMU_TEST_TIMEOUT=120 \
	QEMU_TEST_EXPECT='rust-test: all PASS' ./scripts/run-qemu-test.sh
.PHONY: rust-port rust-test rust-suite ripgrep-port rust-static-port rust-static-test
rust-port: cxx-port
	SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/rust/build.sh $(C_SDK) $(CXX_DIR)/stage $(RUST_DIR)

# The static sysroot only needs the C SDK. Keep it separate from the
# unwinding sysroot even though both use the same target triple.
rust-static-port rust-static-test: RUST_DIR := target/rust-static
rust-static-port: c-sdk
	SAEOS_NM=$(SAEOS_NM) SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/rust/build.sh $(C_SDK) static $(RUST_DIR)

rust-static-test: RUST_IMAGE := static
rust-static-test: rust-static-port
rust-test: RUST_IMAGE := image
rust-test: rust-port
rust-test rust-static-test:
	$(call RUST_CARGO,test) build --release --locked --target $(RUST_TARGET) \
		--manifest-path sources/ports/rust/test/Cargo.toml
	$(if $(filter rust-static-test,$@),./scripts/check-user-elf.sh $(RUST_DIR)/test/$(RUST_TARGET)/release/rust-test)
	$(MKINITRAMFS) build sources/ports/rust/test/$(RUST_IMAGE).toml -o $(RUST_DIR)/test/initramfs.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test,e1000'
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),rtc,user-test,e1000'
	$(RUST_TEST) $(BIOS_TEST_IMAGE) -cpu max -m 1G -smp 4 $(LIBC_TEST_NET)
	$(RUST_TEST) $(BIOS_TEST_IMAGE) -cpu max -m 1G -smp 1 $(LIBC_TEST_NET)
	$(RUST_TEST) $(UEFI_TEST_IMAGE) -cpu max -m 1G -smp 4 $(LIBC_TEST_NET)

# Compare stripped executables without modifying any installed programs.
.PHONY: rust-size
rust-size: rust-port rust-static-port
	$(USER_BUILD) -p hello
	mkdir -p target/rust-size
	llvm-strip -o target/rust-size/no-std target/$(RUST_TARGET)/release/hello
	@set -e; for mode in rust rust-static; do \
		SAEOS_CLANG=$(SAEOS_CLANG) target/$$mode/toolchain/bin/rustc \
			--edition 2024 --target $(RUST_TARGET) -O -Cstrip=symbols \
			sources/ports/rust/test/hello.rs -o target/rust-size/$$mode; \
	done
	./scripts/check-user-elf.sh target/rust-size/rust-static
	@readelf -d target/rust-size/rust | grep -q 'libunwind.so.1'
	@wc -c target/rust-size/no-std target/rust-size/rust target/rust-size/rust-static

# Unchanged, from crates.io.
ripgrep-port: rust-port
	SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/rust/ripgrep.sh $(C_PORTS)/distfiles $(RUST_DIR)

# The tests of core, alloc and std that come with Rust, in one boot. Those left
# out are in skip.txt, each with its reason.
rust-suite: rust-port initramfs-gnu
	$(call RUST_CARGO,test) build --release --locked --target $(RUST_TARGET) \
		--manifest-path sources/ports/rust/test/Cargo.toml
	SAEOS_CLANG=$(SAEOS_CLANG) bash sources/ports/rust/suite.sh $(RUST_DIR)
	$(MKINITRAMFS) build target/initramfs-gnu.toml --add-manifest $(RUST_DIR)/suite/image.toml -o $(RUST_DIR)/suite.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test,e1000'
	INITRAMFS=$(RUST_DIR)/suite.cpio CMDLINE='loglevel=3 $(NET_STATIC) init=/test/rust -- suite' \
		QEMU_TEST_TIMEOUT=1200 QEMU_TEST_EXPECT='suite: 0 programs FAILED' ./scripts/run-qemu-test.sh \
		$(BIOS_TEST_IMAGE) -cpu max -m 4G -smp 4 $(LIBC_TEST_NET)

nasm-port make-port: %-port: c-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash $(C_SDK_SRC)/tools/build-port.sh $* $(C_SDK) $(C_PORTS)
	./scripts/check-user-elf.sh $(C_PORTS)/bin/$*

.PHONY: bash-port bash-build-tools native-bash-test coreutils-source coreutils-port gnu-utils-source gnu-utils-port doas-port procps-port procps-test initramfs-gnu initramfs-dev-gnu native-coreutils-test gnu-coreutils-test
bash-port: dynamic-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/bash/build.sh $(C_SDK) $(C_PORTS)
	@readelf -l $(C_PORTS)/bin/bash | grep -q '/lib/ld-saeos-x86_64.so.1'
	@readelf -d $(C_PORTS)/bin/bash | grep -q 'libc.so.1'
	@test "$$(readelf -d $(C_PORTS)/bin/bash | grep -c '(NEEDED)')" = 1

bash-build-tools: c-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/bash/build-tools.sh $(C_SDK) $(C_PORTS)
	@for tool in awk chmod cmp cp expr grep od rmdir sed sort test tr; do ./scripts/check-user-elf.sh $(C_PORTS)/bash-tools/$$tool || exit; done

coreutils-source:
	bash sources/ports/coreutils/prepare.sh $(C_PORTS)

coreutils-port: dynamic-sdk coreutils-source
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/coreutils/build.sh $(C_SDK) $(C_PORTS)

gnu-utils-source:
	bash sources/ports/gnu-utils/prepare.sh $(C_PORTS)

gnu-utils-port: dynamic-sdk gnu-utils-source
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/gnu-utils/build.sh $(C_SDK) $(C_PORTS)

doas-port: dynamic-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/opendoas/build.sh $(C_SDK) $(C_PORTS)
	@readelf -l $(C_PORTS)/opendoas/bin/doas | grep -q '/lib/ld-saeos-x86_64.so.1'
	@readelf -d $(C_PORTS)/opendoas/bin/doas | grep -q 'libc.so.1'
	@test "$$(readelf -d $(C_PORTS)/opendoas/bin/doas | grep -c '(NEEDED)')" = 1

.PHONY: wayland-abi-test wayland-fetch wayland-ports initramfs-wayland wayland-test
wayland-abi-test: dynamic-sdk
	mkdir -p $(C_SDK)/tests
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -pie -O2 sources/ports/wayland/wayland-abi-test.c -o $(C_SDK)/tests/wayland-abi-test
	$(MKINITRAMFS) build sources/ports/wayland/wayland-abi.toml -o $(C_SDK)/tests/wayland-abi.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	INITRAMFS=$(C_SDK)/tests/wayland-abi.cpio CMDLINE='init=/test/wayland-abi-test' QEMU_TEST_EXPECT='wayland abi test PASS' ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 2
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),rtc,user-test'
	INITRAMFS=$(C_SDK)/tests/wayland-abi.cpio CMDLINE='init=/test/wayland-abi-test' QEMU_TEST_EXPECT='wayland abi test PASS' ./scripts/run-qemu-test.sh $(UEFI_TEST_IMAGE) -m 1G -smp 2

wayland-fetch:
	bash sources/ports/wayland/fetch.sh $(C_PORTS)

wayland-ports: dynamic-sdk wayland-fetch
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/wayland/build-libs.sh $(C_SDK) $(C_PORTS)
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/wayland/build-wlroots.sh $(C_SDK) $(C_PORTS)

ifeq ($(GNU_CORE_UTILS_ENABLED),)
initramfs-wayland: userspace wayland-ports
	$(MKINITRAMFS) build initramfs.toml --add-manifest sources/ports/wayland/wayland-runtime-base.toml --add-manifest sources/ports/wayland/wayland-initramfs.toml -o $(C_PORTS)/initramfs-wayland.cpio
else
initramfs-wayland: initramfs-gnu wayland-ports
	$(MKINITRAMFS) build target/initramfs-gnu.toml --add-manifest sources/ports/wayland/wayland-initramfs.toml -o $(C_PORTS)/initramfs-wayland.cpio
endif

wayland-test: initramfs-wayland
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test,virtio-gpu,gpm'
	INITRAMFS=$(C_PORTS)/initramfs-wayland.cpio CMDLINE='init=/bin/sh -- /usr/bin/run-wayland-test.sh' \
		QEMU_TEST_EXPECT='saeos-wl-demo: committed' \
		QEMU_TEST_SCREENDUMPS="$$(printf '%s\n' 'saeos-wl-demo: committed|$(abspath target/wayland-bios.ppm)|saeos-gpu-a')" \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 2G -smp 2 -vga std -nic none $(MULTI_GPU_A_DEVICE)
	python3 sources/ports/wayland/check-screendump.py $(abspath target/wayland-bios.ppm) ff3366 153600

procps-port: dynamic-sdk
	SAEOS_CLANG=$(SAEOS_CLANG) SAEOS_AR=$(SAEOS_AR) bash sources/ports/procps/build.sh $(C_SDK) $(C_PORTS)
	@readelf -l $(C_PORTS)/procps/bin/ps | grep -q '/lib/ld-saeos-x86_64.so.1'
	@readelf -d $(C_PORTS)/procps/bin/ps | grep -q 'libc.so.1'
	@test "$$(readelf -d $(C_PORTS)/procps/bin/ps | grep -c '(NEEDED)')" = 1

# The unmodified ps of Linux must understand the /proc of SaeOS.
procps-test: userspace procps-port
	$(MKINITRAMFS) build initramfs.toml --add-manifest sources/ports/procps/test-initramfs.toml -o $(C_PORTS)/procps-test.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	INITRAMFS=$(C_PORTS)/procps-test.cpio CMDLINE='loglevel=warn init=/bin/sh -- /test/ps-test.sh' \
		QEMU_TEST_EXPECT="$$(printf '^ +1 [?] +[0-9:]+ sh\nroot +1 +0 +0 [0-9:]+ [?] +[0-9:]+ /bin/sh /test/ps-test.sh\n^/bin/sh\n^[[]klog-screen[]]\nprocps test: PASS')" \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G

gnu-coreutils-test: initramfs-gnu
	$(MKINITRAMFS) build target/initramfs-gnu.toml --add-manifest sources/ports/coreutils/gnu-switch-test.toml -o $(C_PORTS)/gnu-coreutils-test.cpio
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,virtio-rng,user-test'
	INITRAMFS=$(C_PORTS)/gnu-coreutils-test.cpio CMDLINE='loglevel=warn init=/bin/sh -- /test/gnu-switch-test.sh' \
		QEMU_TEST_EXPECT="$$(printf 'GNU coreutils.*9\.7\nlibc\.so\.1 => /lib/libc\.so\.1\n/dev/tty\ntty-silent-status-0\nnot a tty\nnotty-status-1\nstty-a-status-0\n25 80\nstty-noecho-status-0\nstty-sane-status-0\nstdbuf-auto-ok\n2 /tmp/gnu-work/uniq\.txt\nsha256-status-0\nsysctl-status-0\nmount-status-0\nlspci-status-0\n4755\ndoas-conf-status-0\npatch-cmp-status-0\ngzip-roundtrip-ok\ngawk-sum-60\n/bin/ls\ntime-status-0\nbc-out-42\ndc-out-7\ned-out-hello-saeos\nm4-out-SAEOS-OK\nfind-xargs-count-2\ntar-gz-roundtrip-ok\ncpio-roundtrip-ok\nGNU_CORE_UTILS=y image test: PASS')" \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G $(DEV_RNG)

native-bash-test: initramfs-dev
	$(MKINITRAMFS) build target/dev-image.toml --add-manifest sources/ports/bash/test-initramfs.toml -o $(C_PORTS)/native-bash-test.cpio
	+$(KERNEL_MAKE) bios PROFILE=release FEATURES='$(BIOS_TEST_FEATURES),user-test'
	INITRAMFS=$(C_PORTS)/native-bash-test.cpio CMDLINE='loglevel=warn init=/bin/bash -- --noprofile --norc /test/bash-native-test.sh' \
		QEMU_TEST_TIMEOUT=$${QEMU_TEST_TIMEOUT:-3600} QEMU_TEST_EXPECT="$$(printf 'SaeOS cross-built Bash: PASS\nSaeOS guest-built Bash: PASS')" \
		./scripts/run-qemu-test.sh ./scripts/runner-bios-x86_64.sh target/$(BIOS_TARGET)/release/$(KERNEL) -m $(DEV_RUN_MEM) -smp 2 $(ACCEL_ARGS)

native-coreutils-test: initramfs-dev
	$(MKINITRAMFS) build target/dev-image.toml --add-manifest sources/ports/coreutils/test-initramfs.toml -o $(C_PORTS)/native-coreutils-test.cpio
	+$(KERNEL_MAKE) bios PROFILE=release FEATURES='$(BIOS_TEST_FEATURES),rtc,virtio-rng,user-test'
	INITRAMFS=$(C_PORTS)/native-coreutils-test.cpio CMDLINE='loglevel=warn init=/bin/bash -- --noprofile --norc /test/coreutils-native-test.sh' \
		QEMU_TEST_TIMEOUT=$${QEMU_TEST_TIMEOUT:-3600} QEMU_TEST_EXPECT="$$(printf 'GNU Coreutils dynamic smoke suite: PASS\nSaeOS guest-built dynamic Coreutils: PASS')" \
		./scripts/run-qemu-test.sh ./scripts/runner-bios-x86_64.sh target/$(BIOS_TARGET)/release/$(KERNEL) -m $(DEV_RUN_MEM) -smp 1 $(ACCEL_ARGS) $(DEV_RNG)

c-port-fixture: c-sdk
	mkdir -p $(C_SDK)/tests
	SAEOS_CLANG=$(SAEOS_CLANG) $(C_SDK)/saeos-cc -std=c11 -O2 -Wall -Wextra -Werror $(C_SDK_SRC)/tests/ports/port-test.c -o $(C_SDK)/tests/port-test
	./scripts/check-user-elf.sh $(C_SDK)/tests/port-test
	bash $(C_SDK_SRC)/tests/ports/prepare-port-test.sh $(C_PORTS)/fixture
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'

nasm-port-test: nasm-port c-port-fixture
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/ports/port-initramfs.toml -o $(C_PORTS)/nasm-test.cpio
	INITRAMFS=$(C_PORTS)/nasm-test.cpio CMDLINE='init=/test/port-test -- nasm' QEMU_TEST_EXPECT='saeos NASM: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 2

make-port-test: nasm-port make-port c-port-fixture
	$(USER_BUILD) -p sh
	$(MKINITRAMFS) build $(C_SDK_SRC)/tests/ports/port-initramfs.toml -o $(C_PORTS)/make-test.cpio --test-fixtures
	INITRAMFS=$(C_PORTS)/make-test.cpio CMDLINE='init=/test/port-test -- make' QEMU_TEST_EXPECT='saeos parallel Make: PASS' \
		./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -m 1G -smp 2

# OpenSSL is opt-in: normal userspace/image targets never download its sources.
.PHONY: openssl-port openssl-ca openssl-userspace initramfs-openssl openssl-test
openssl-port: c-sdk
	SAEOS_AR=$(SAEOS_AR) bash sources/ports/openssl/build.sh $(C_SDK) $(C_PORTS)
	./scripts/check-user-elf.sh $(C_PORTS)/bin/openssl

openssl-ca:
	bash sources/ports/openssl/ca.sh $(C_PORTS)

openssl-userspace: openssl-port
	CARGO_TARGET_DIR=target/openssl-userspace $(USER_BUILD) -p coreutils --features openssl-https
	./scripts/check-user-elf.sh target/openssl-userspace/$(RUST_TARGET)/release/curl

initramfs-openssl: userspace openssl-userspace openssl-ca
	python3 scripts/openssl-image.py
	$(MKINITRAMFS) build target/openssl-image.toml -o target/initramfs-openssl.cpio


LUA_DISTFILE := $(C_PORTS)/distfiles/lua-5.4.9.tar.gz

$(LUA_DISTFILE):
	mkdir -p $(dir $@)
	@set -eu; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
		curl --fail --show-error --silent --location https://www.lua.org/ftp/$(notdir $@) -o "$$tmp"; \
		sha=$$(cut -d' ' -f1 sources/ports/llvm/lua.sha256); \
		printf '%s  %s\n' "$$sha" "$$tmp" | sha256sum -c -; mv "$$tmp" "$@"

.PHONY: native-lua-test native-dynamic-lua-test ldso-bench ldso-perf-test
.PHONY: ldso-audit-bench ldso-perf-v12-test
ldso-audit-bench: initramfs-dev $(LUA_DISTFILE)
	+python3 scripts/ldso-perf.py $(MAKE) --audit

ldso-perf-v12-test: initramfs-dev $(LUA_DISTFILE) target/v12/.built target/v13/.built
	+python3 scripts/ldso-perf.py $(MAKE) --legacy

ldso-perf-test: initramfs-dev $(LUA_DISTFILE) target/v14/.built
	+python3 scripts/ldso-perf.py $(MAKE)

.PHONY: ldso-namespace-bench
ldso-namespace-bench: initramfs-dev $(LUA_DISTFILE)
	+python3 scripts/ldso-perf.py $(MAKE) --namespaces

ldso-bench: LUA_TEST_FLAGS = -DDYNAMIC_LUA -DLDSO_BENCH
ldso-bench: export LDSO_BENCH = 1
ldso-bench: export DYNAMIC_LUA_TEST = 1
native-dynamic-lua-test: LUA_TEST_FLAGS = -DDYNAMIC_LUA
native-dynamic-lua-test: export DYNAMIC_LUA_TEST = 1
native-lua-test native-dynamic-lua-test ldso-bench: initramfs-dev $(LUA_DISTFILE)
	$(C_SDK)/saeos-cc -O2 -Wall -Wextra -Werror $(LUA_TEST_FLAGS) sources/ports/llvm/native-test.c -o target/native-toolchain/native-test
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),e1000,dhcp,rtc,user-test'
	python3 scripts/native-lua-test.py ./scripts/runner-bios-x86_64.sh target/$(BIOS_TARGET)/debug/$(KERNEL) $(LUA_DISTFILE) $(if $(filter true,$(KVM)),--kvm)
	+$(KERNEL_MAKE) uefi FEATURES='$(UEFI_TEST_FEATURES),e1000,dhcp,rtc,user-test'
	python3 scripts/native-lua-test.py ./scripts/runner-uefi-x86_64.sh target/$(UEFI_TARGET)/debug/$(KERNEL).efi $(LUA_DISTFILE) $(if $(filter true,$(KVM)),--kvm)
