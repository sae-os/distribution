# SuperTuxKart with SDL and OpenAL on /dev/dsp.
GAMES_SRC := sources/ports/games
GAMES_DIR := target/games
GAMES_TEST = INITRAMFS=$(GAMES_DIR)/test/$(1).cpio ./scripts/run-qemu-test.sh $(BIOS_TEST_IMAGE) -smp 4 -nic none

.PHONY: games-ports games-test-image games-test
games-ports: hyprland-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(GAMES_SRC)/build.sh $(C_SDK) $(C_PORTS)/distfiles $(CXX_DIR)/stage $(HYPRLAND_DIR)/sysroot $(GAMES_DIR)

games-test-image: games-ports
	SAEOS_CLANG=$(SAEOS_CLANG) bash $(GAMES_SRC)/test/build.sh $(C_SDK) $(CXX_DIR)/stage $(GAMES_DIR) $(GAMES_DIR)/test
	$(MKINITRAMFS) build $(GAMES_DIR)/test/sound/image.toml -o $(GAMES_DIR)/test/sound.cpio
	$(MKINITRAMFS) build $(GAMES_DIR)/test/race/image.toml -o $(GAMES_DIR)/test/race.cpio

# Tones through SDL and OpenAL, which QEMU records, and a lap that the computer
# drives without graphics.
GAMES_TONES := 440:1 1000:0.5 660:2 880:0.5
GAMES_SOUND = CMDLINE='init=/test/run -- /usr/bin/games-sound' QEMU_TEST_EXPECT='games-sound: PASS' \
	QEMU_TEST_POSTCHECK='./scripts/check-wav.py $(GAMES_DIR)/test/$(1).wav $(GAMES_TONES)' \
	$(call GAMES_TEST,sound) -m 1G -audiodev wav$(COMMA)id=snd$(COMMA)path=$(GAMES_DIR)/test/$(1).wav
GAMES_RNG := -object rng-random,id=rng,filename=/dev/urandom -device virtio-rng-pci,rng=rng,disable-legacy=on
games-test: games-test-image
	+$(KERNEL_MAKE) bios FEATURES='$(BIOS_TEST_FEATURES),rtc,user-test'
	$(call GAMES_SOUND,hda) $(HDA_DEVICES)
	$(call GAMES_SOUND,ac97) $(AC97_DEVICES)
	CMDLINE='init=/test/run -- /usr/bin/supertuxkart --no-graphics --no-sound --track=olivermath --numkarts=3 --profile-laps=1' \
	QEMU_TEST_EXPECT='Average FPS' $(call GAMES_TEST,race) -m 4G $(GAMES_RNG)
