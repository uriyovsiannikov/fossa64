.DEFAULT_GOAL := kernel
OPEN_SILLICON_ROOT := $(CURDIR)
include src/mk/common.mk
ROOT_IMAGE ?= $(BUILD_DIR)/root.img
LIVE_ROOT_IMAGE := $(BUILD_DIR)/live-root.img
QEMU_CPU ?= max
include src/kernel/drivers/input/usb/Makefile
include src/kernel/Makefile
include src/kernel/module/Makefile
include src/user/Makefile
include src/user/pkg/Makefile
include src/mk/output.mk

ifneq ($(filter clean,$(MAKECMDGOALS)),)
.NOTPARALLEL:
endif

.PHONY: clean iso live-iso kernel modules root run run-gui run-live check-ovmf pkg-new pkg-publish
root: $(ROOT_IMAGE)

pkg-new:
	python3 src/tools/pkg/scripts/pkg-new.py "$(NAME)" "$(VERSION)" "$(DESCRIPTION)"

pkg-publish:
	PKGS="$(PKGS)" python3 src/tools/pkg/scripts/pkg-publish.py

check-ovmf:
	@test -n "$(OVMF_CODE)" && test -r "$(OVMF_CODE)" || { \
		echo 'UEFI firmware not found. Install OVMF/edk2 or set OVMF_CODE=/path/to/firmware.fd.' >&2; \
		exit 1; \
	}

run: check-ovmf iso $(ROOT_IMAGE)
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" -cdrom $(BUILD_DIR)/opensillicon.iso \
		-drive file=$(ROOT_IMAGE),if=none,id=rootdisk,format=raw \
		-device ide-hd,drive=rootdisk,bus=ide.0 \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 \
		-serial stdio -display none

run-live: check-ovmf live-iso
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -smp 2 -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" \
		-cdrom $(BUILD_DIR)/opensillicon-live.iso \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 -serial stdio

run-gui: check-ovmf
	$(QEMU) -machine q35 -cpu $(QEMU_CPU) -m 1024M -smp 8 -drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" -cdrom $(BUILD_DIR)/opensillicon.iso \
		-drive file=$(ROOT_IMAGE),if=none,id=rootdisk,format=raw \
		-device ide-hd,drive=rootdisk,bus=ide.0 -nic none \
		-netdev user,id=net0,net=10.15.3.0/24,host=10.15.3.2,dhcpstart=10.15.3.15 \
		-device e1000,netdev=net0,id=e1000,mac=52:54:00:15:03:01 \
		-serial stdio -display gtk

clean:
	rm -rf $(BUILD_DIR)

include src/user/thirdparty/musl/opensillicon/Makefile

.PHONY: nvme-check
nvme-check: check-ovmf iso $(ROOT_IMAGE)
	python3 src/tools/check_nvme.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/opensillicon.iso" "$(ROOT_IMAGE)"

OVMF_VARS ?= $(subst OVMF_CODE,OVMF_VARS,$(OVMF_CODE))
.PHONY: dual-check
dual-check: check-ovmf live-iso
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include src/user/storage/test_esp.c \
		src/user/storage/esp.c src/user/storage/esp_update.c src/user/storage/encoding.c \
		-o $(BUILD_DIR)/test_esp
	$(BUILD_DIR)/test_esp
	python3 src/tools/check_dual.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/opensillicon-live.iso" "$(OVMF_VARS)"

.PHONY: preinstall-check
preinstall-check: check-ovmf live-iso format-errors-check
	python3 src/tools/check_preinstall.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/opensillicon-live.iso" "$(OVMF_VARS)"

.PHONY: format-errors-check
format-errors-check: | $(BUILD_DIR)
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include src/user/storage/test_format_errors.c \
		src/user/storage/esp.c src/user/storage/newfs.c src/user/storage/encoding.c \
		-o $(BUILD_DIR)/test_format_errors
	$(BUILD_DIR)/test_format_errors

# Requires KVM with x2APIC support on the host.
.PHONY: apic-check
apic-check: madt-check check-ovmf iso $(ROOT_IMAGE)
	python3 src/tools/check_nvme.py --apic "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/opensillicon.iso" "$(ROOT_IMAGE)"

.PHONY: madt-check
madt-check: | $(BUILD_DIR)
	$(CC) -std=c11 -ffreestanding -ffunction-sections -fdata-sections \
		-Isrc/include -Isrc/limine -DOPEN_SILLICON_KERNEL \
		-isystem $(ACPICA_ROOT)/include -c src/kernel/arch/x86_64/firmware/acpi.c \
		-o $(BUILD_DIR)/test_acpi.o
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Wl,--gc-sections \
		src/tools/test_madt.c $(BUILD_DIR)/test_acpi.o -o $(BUILD_DIR)/test_madt
	$(BUILD_DIR)/test_madt

# Optional Wayland session. Keep third-party downloads out of the base build.
WESTON_DIR := $(BUILD_DIR)/weston
WESTON_BIN := $(WESTON_DIR)/weston
.PHONY: weston weston-package weston-iso weston-check run-weston
WESTON_CLIENTS := $(WESTON_DIR)/weston-terminal $(WESTON_DIR)/weston-desktop-shell
weston: $(WESTON_BIN) $(WESTON_CLIENTS)

$(WESTON_BIN) $(WESTON_CLIENTS) &: $(X11_PREFIX)/lib/libfreetype.a $(LIBC_ARCHIVE) $(wildcard src/user/weston/* src/user/weston/clients/*) \
		src/user/thirdparty/musl/opensillicon/linker.ld
	bash src/user/weston/build.sh

WESTON_FONTS := src/tools/pkg/repo/_src/twm/fonts/truetype/liberation
WESTON_DEPS := src/tools/pkg/repo/_src/twm/deps
WESTON_DATA := $(WESTON_DIR)/weston-10.0.1/data
$(WESTON_DIR)/stage.ready: $(WESTON_BIN) $(WESTON_CLIENTS) Makefile \
		$(wildcard $(WESTON_FONTS)/Liberation*.ttf)
	mkdir -p $(WESTON_DIR)/stage/usr/bin $(WESTON_DIR)/stage/usr/share/weston
	cp $(WESTON_BIN) $(WESTON_CLIENTS) $(WESTON_DIR)/stage/usr/bin/
	cp $(addprefix $(WESTON_DATA)/,terminal.png icon_window.png sign_close.png sign_minimize.png sign_maximize.png pattern.png) \
		$(WESTON_FONTS)/LiberationMono-Regular.ttf $(WESTON_FONTS)/LiberationMono-Bold.ttf \
		$(WESTON_FONTS)/LiberationSans-Regular.ttf $(WESTON_FONTS)/LiberationSans-Bold.ttf \
		$(WESTON_DIR)/stage/usr/share/weston/
	cat $(WESTON_DIR)/licenses.txt $(WESTON_DATA)/COPYING $(WESTON_FONTS)/OFL.txt \
		$(WESTON_DEPS)/freetype/docs/FTL.TXT $(WESTON_DEPS)/libpng/LICENSE $(WESTON_DEPS)/libz/LICENSE \
		>$(WESTON_DIR)/stage/usr/share/weston/licenses.txt
	touch $@

weston-package: $(WESTON_DIR)/stage.ready $(BUILD_DIR)/pkg/pkg-build
	$(BUILD_DIR)/pkg/pkg-build weston 10.0.1 $(WESTON_DIR)/stage \
		$(WESTON_DIR)/weston-10.0.1.spkg 'Weston desktop with Pixman and terminal'

weston-iso: $(WESTON_DIR)/check.iso

$(WESTON_DIR)/check.iso: $(WESTON_DIR)/stage.ready $(BUILD_DIR)/populate_root $(RUNTIME_FILES) $(COREUTILS_ELFS) \
		$(BUILD_DIR)/init.elf $(BUILD_DIR)/shell.elf src/user/init/console.conf \
		$(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio src/tools/packers/mksilliconfs.py
	sh src/user/weston/iso.sh $(COREUTILS_ELFS)

.PHONY: weston-i915-iso
weston-i915-iso: $(WESTON_DIR)/i915.iso

I915_GUC_FW ?= /usr/lib/firmware/i915/mtl_guc_70.bin.zst
I915_GUC_LICENSE ?= /usr/share/licenses/linux-firmware-intel/LICENSE.i915
.PHONY: weston-i915-guc-iso
weston-i915-guc-iso: $(WESTON_DIR)/i915-guc.iso
$(WESTON_DIR)/i915-guc.iso: $(I915_GUC_FW) $(I915_GUC_LICENSE) check-i915

$(WESTON_DIR)/i915.iso $(WESTON_DIR)/i915-guc.iso: $(WESTON_DIR)/check.iso Makefile
	@set -eu; tree=$$(mktemp -d '$(WESTON_DIR)/i915.XXXXXX'); \
	image=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -rf "$$tree"; rm -f "$$image"' EXIT HUP INT TERM; \
	cp -r $(WESTON_DIR)/iso/EFI $(WESTON_DIR)/iso/boot "$$tree/"; \
	if [ '$(@F)' = i915-guc.iso ]; then \
		zstd -dc -- '$(I915_GUC_FW)' > "$$tree/boot/mtl_guc_70.bin"; \
		$(BUILD_DIR)/test-i915-guc "$$tree/boot/mtl_guc_70.bin"; \
		cp '$(I915_GUC_LICENSE)' "$$tree/boot/LICENSE.i915"; \
	fi; \
	entry() { \
		printf '/%s\n    protocol: limine\n    path: boot():/boot/kernel.elf\n' "$$1"; \
		printf '    module_path: boot():/boot/initramfs.cpio\n    module_string: initramfs\n'; \
		printf '    module_path: boot():/boot/root.img\n    module_string: live-root\n'; \
		if { [ "$$3" = i915=memory ] || [ "$$3" = i915=wopcm ] || [ "$$3" = i915=guc-reset ] || [ "$$3" = i915=guc-pin ] || [ "$$3" = i915=guc-load ] || [ "$$3" = i915=guc-ct ] || [ "$$3" = i915=bcs-pin ] || [ "$$3" = i915=bcs-register ] || [ "$$3" = i915=bcs-copy ] || [ "$$3" = i915=bcs-damage ] || [ "$$3" = i915=bcs-present ]; } && [ -f "$$tree/boot/mtl_guc_70.bin" ]; then \
			printf '    module_path: boot():/boot/mtl_guc_70.bin\n    module_string: i915/mtl_guc_70.bin\n'; \
		fi; \
		printf '    resolution: %s\n    cmdline: %s\n' "$$2" "$$3"; \
	}; \
	{ printf 'timeout: 10\n'; \
	  entry 'Weston Live (Intel 7d51 display probe)' 3120x2080x32 i915=probe; \
	  entry 'Weston Live (Intel 7d51 AUX probe)' 3120x2080x32 i915=aux; \
	  entry 'Weston Live (fallback)' 1024x768x32 i915=off; \
	  entry 'Weston Live (Intel 7d51 memory scan)' 3120x2080x32 i915=memory; \
	  entry 'Weston Live (EXPERIMENTAL Intel 7d51 hardware flips)' 3120x2080x32 i915=flip; \
	  entry 'Weston Live (EXPERIMENTAL Intel 7d51 flips + vblank MSI)' 3120x2080x32 'i915=flip i915_irq=msi'; \
	  if [ '$(@F)' = i915-guc.iso ]; then \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GT forcewake + WOPCM)' 3120x2080x32 i915=wopcm; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC reset only)' 3120x2080x32 i915=guc-reset; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC reset + pin GGTT, DMA off)' 3120x2080x32 i915=guc-pin; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC DMA upload, may hang)' 3120x2080x32 i915=guc-load; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC CT enable, may hang)' 3120x2080x32 i915=guc-ct; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC + BCS0 pin, may hang)' 3120x2080x32 i915=bcs-pin; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC BCS0 registration, may hang)' 3120x2080x32 i915=bcs-register; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC BCS0 4K copy, may hang)' 3120x2080x32 i915=bcs-copy; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC BCS0 damage copies, may hang)' 3120x2080x32 i915=bcs-damage; \
		entry 'Weston Live (EXPERIMENTAL Intel 7d51 GuC BCS0 presentation, may hang)' 3120x2080x32 i915=bcs-present; \
	  fi; } > "$$tree/limine.conf"; \
	$(XORRISO) -as mkisofs -R -r -J --efi-boot boot/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label "$$tree" -o "$$image"; \
	mv "$$image" "$@"

weston-check: check-ovmf weston-iso
	python3 src/user/weston/check.py

.PHONY: weston-bcs-check
weston-bcs-check: check-ovmf weston-i915-guc-iso
	python3 src/user/weston/check.py --bcs-present

# Keep the test-only card wrapper out of both distributable ISO trees.
.PHONY: weston-drm-check weston-flip-check
weston-drm-check: WESTON_TEST_KIND := drm
weston-flip-check: WESTON_TEST_KIND := flip
weston-flip-check: WESTON_TEST_CFLAGS := -DTEST_FLIP_EVENTS
weston-flip-check: WESTON_TEST_WRAP := --wrap=i915_boot_snapshot --wrap=i915_page_flip \
	--wrap=i915_vblank_watchdog --wrap=i915_vblank_count
WESTON_DRM_TEST = $(WESTON_DIR)/$(WESTON_TEST_KIND)-test
weston-drm-check weston-flip-check: check-ovmf weston-iso
	mkdir -p $(WESTON_DRM_TEST)/iso
	cp -r $(WESTON_DIR)/iso/. $(WESTON_DRM_TEST)/iso/
	$(CC) $(KERNEL_CFLAGS) $(WESTON_TEST_CFLAGS) -c $(I915_DIR)/test_card_qemu.c -o $(WESTON_DRM_TEST)/card.o
	$(LD) $(KERNEL_LDFLAGS) --wrap=drm_card_available $(WESTON_TEST_WRAP) $(WESTON_DRM_TEST)/card.o \
		$(KERNEL_OBJECTS) $(USBX_KERNEL_OBJECTS) $(BUILD_DIR)/usbx/libusbx.a \
		-o $(WESTON_DRM_TEST)/iso/boot/kernel.elf
	$(XORRISO) -as mkisofs -R -r -J --efi-boot boot/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		$(WESTON_DRM_TEST)/iso -o $(WESTON_DRM_TEST)/check.iso
	python3 src/user/weston/check.py --$(WESTON_TEST_KIND)

run-weston: check-ovmf weston-iso
	$(QEMU) -cpu $(QEMU_CPU) -m 1024 -smp 2 -nic none -serial stdio \
		-drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" -cdrom $(WESTON_DIR)/check.iso
