.DEFAULT_GOAL := kernel
FOSSA64_ROOT := $(CURDIR)
include src/mk/common.mk
ROOT_IMAGE ?= $(BUILD_DIR)/root.img
LIVE_ROOT_IMAGE := $(BUILD_DIR)/live-root.img
QEMU_CPU ?= max
include src/kernel/drivers/input/usb/Makefile
include src/kernel/Makefile
# Use locally staged Intel firmware when present. IWL_FW_DIR= opts out.
IWL_FW_DIR ?= $(wildcard $(BUILD_DIR)/iwl-fw)
include src/kernel/module/Makefile
include src/user/Makefile
include src/mk/output.mk

ifneq ($(filter clean,$(MAKECMDGOALS)),)
.NOTPARALLEL:
endif

.PHONY: clean iso live-iso kernel modules root run run-gui run-live check-ovmf
root: $(ROOT_IMAGE)

check-ovmf:
	@test -n "$(OVMF_CODE)" && test -r "$(OVMF_CODE)" || { \
		echo 'UEFI firmware not found. Install OVMF/edk2 or set OVMF_CODE=/path/to/firmware.fd.' >&2; \
		exit 1; \
	}

run: check-ovmf iso $(ROOT_IMAGE)
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" -cdrom $(BUILD_DIR)/fossa64.iso \
		-drive file=$(ROOT_IMAGE),if=none,id=rootdisk,format=raw \
		-device ide-hd,drive=rootdisk,bus=ide.0 \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 \
		-serial stdio -display none

run-live: check-ovmf live-iso
.PHONY: run-pcc run-pcc-native run-pcc-disk run-pcc-native-disk
run-pcc: check-ovmf pcc-iso
run-pcc-native: check-ovmf pcc-native-iso

# Both disk modes share a separate writable image. Initialize it once,
# never refreshing it implicitly from a newer build of the live root.
PCC_DISK ?= $(BUILD_DIR)/pcc-root.img
$(BUILD_DIR)/pcc-root.img: | $(LIVE_ROOT_IMAGE)
	@set -eu; tmp=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -f "$$tmp"' EXIT HUP INT TERM; \
	cp "$(LIVE_ROOT_IMAGE)" "$$tmp"; ln "$$tmp" '$@'

run-pcc-disk: check-ovmf pcc-disk-iso $(PCC_DISK)
run-pcc-native-disk: check-ovmf pcc-native-disk-iso $(PCC_DISK)
run-pcc-disk run-pcc-native-disk: private PCC_DRIVE = -drive file="$(PCC_DISK)",if=none,id=rootdisk,format=raw -device ide-hd,drive=rootdisk,bus=ide.0
run-live run-pcc run-pcc-native run-pcc-disk run-pcc-native-disk:
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -smp 2 -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" \
		-cdrom $(BUILD_DIR)/fossa64-$(patsubst run-%,%,$@).iso \
		$(PCC_DRIVE) \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 -serial stdio

run-gui: check-ovmf iso
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -smp 8 -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" -cdrom $(BUILD_DIR)/fossa64.iso \
		-drive file=$(ROOT_IMAGE),if=none,id=rootdisk,format=raw \
		-device ide-hd,drive=rootdisk,bus=ide.0 -nic none \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 \
		-serial stdio -display gtk

clean:
	rm -rf $(BUILD_DIR)

include src/user/thirdparty/musl/fossa64/Makefile

include tests/boot.mk
include src/user/weston/Makefile
