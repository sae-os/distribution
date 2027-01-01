.PHONY: menuconfig defconfig tinyconfig olddefconfig savedefconfig

menuconfig:
	$(RATCONF) menuconfig

defconfig:
	$(RATCONF) defconfig

tinyconfig:
	$(RATCONF) tinyconfig

olddefconfig:
	$(RATCONF) olddefconfig

savedefconfig:
	$(RATCONF) savedefconfig

.PHONY: randconfig
randconfig:
	$(RATCONF) randconfig

.PHONY: oldconfig listnewconfig allnoconfig allyesconfig config-check config-features config-diff
oldconfig listnewconfig allnoconfig allyesconfig:
	$(RATCONF) $@

config-check:
	$(RATCONF) check

config-features:
	$(RATCONF) effective

config-diff:
	$(RATCONF) diff
