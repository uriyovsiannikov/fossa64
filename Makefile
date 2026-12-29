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

.PHONY: nvme-check
nvme-check: check-ovmf iso $(ROOT_IMAGE)
	python3 src/tools/check_nvme.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64.iso" "$(ROOT_IMAGE)"

OVMF_VARS ?= $(subst OVMF_CODE,OVMF_VARS,$(OVMF_CODE))
.PHONY: dual-check
dual-check: check-ovmf live-iso
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include src/user/storage/test_esp.c \
		src/user/storage/esp.c src/user/storage/esp_update.c src/user/storage/encoding.c \
		-o $(BUILD_DIR)/test_esp
	$(BUILD_DIR)/test_esp
	python3 src/tools/check_dual.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64-live.iso" "$(OVMF_VARS)"

.PHONY: preinstall-check
preinstall-check: check-ovmf live-iso format-errors-check
	python3 src/tools/check_preinstall.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64-live.iso" "$(OVMF_VARS)"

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
		"$(BUILD_DIR)/fossa64.iso" "$(ROOT_IMAGE)"

.PHONY: madt-check
madt-check: | $(BUILD_DIR)
	$(CC) -std=c11 -ffreestanding -ffunction-sections -fdata-sections \
		-Isrc/include -Isrc/limine -DFOSSA64_KERNEL \
		-isystem $(ACPICA_ROOT)/include -c src/kernel/arch/x86_64/firmware/acpi.c \
		-o $(BUILD_DIR)/test_acpi.o
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Wl,--gc-sections \
		src/tools/test_madt.c $(BUILD_DIR)/test_acpi.o -o $(BUILD_DIR)/test_madt
	$(BUILD_DIR)/test_madt

# Optional Wayland session. Keep third-party downloads out of the base build.
FOSSA64_REPO ?= $(HOME)/fossa64-repo
PORTS_DIR := $(abspath $(FOSSA64_REPO))
WESTON_FREETYPE := $(PORTS_DIR)/build/x11/prefix/lib/libfreetype.a
WESTON_DIR := $(BUILD_DIR)/weston
WESTON_BIN := $(WESTON_DIR)/weston
.PHONY: weston weston-deps weston-iso weston-check run-weston
WESTON_CLIENTS := $(WESTON_DIR)/weston-terminal $(WESTON_DIR)/weston-desktop-shell
weston: $(WESTON_BIN) $(WESTON_CLIENTS)

weston-deps: musl
	@test -f "$(PORTS_DIR)/mk/ports.mk" || { \
		echo 'Weston needs the ports tree. Set FOSSA64_REPO=/path/to/fossa64-repo.' >&2; exit 1; }
	+$(MAKE) -C "$(PORTS_DIR)" FOSSA64_SRC="$(CURDIR)" weston-deps

$(WESTON_FREETYPE): | weston-deps
	@test -s "$@"

$(WESTON_BIN) $(WESTON_CLIENTS) &: $(WESTON_FREETYPE) $(LIBC_ARCHIVE) $(wildcard src/user/weston/* src/user/weston/clients/*) \
		src/user/thirdparty/musl/fossa64/linker.ld
	FOSSA64_REPO="$(PORTS_DIR)" bash src/user/weston/build.sh

WESTON_FONTS := $(PORTS_DIR)/ports/twm/fonts/truetype/liberation
WESTON_DEPS := $(PORTS_DIR)/ports/twm/deps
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

weston-iso: $(WESTON_DIR)/check.iso

WESTON_IWL_MODULE := $(if $(IWL_FW_FILES),$(BUILD_DIR)/modules/iwlprobe.ko)
$(WESTON_DIR)/check.iso: src/user/weston/iso.sh $(BUILD_DIR)/iwl-config $(WESTON_IWL_MODULE) $(IWL_FW_FILES) $(IWL_PNVM) \
		$(WESTON_DIR)/stage.ready $(BUILD_DIR)/populate_root $(RUNTIME_FILES) $(COREUTILS_ELFS) $(PSC_POLICIES) \
		$(BUILD_DIR)/init.elf $(BUILD_DIR)/shell.elf src/user/init/console.conf \
		$(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio src/tools/packers/mksilliconfs.py
	PSC_POLICIES='$(PSC_POLICIES)' sh src/user/weston/iso.sh '$(WESTON_IWL_MODULE)' '$(firstword $(IWL_FW_FILES))' \
		'$(word 2,$(IWL_FW_FILES))' '$(IWL_PNVM)' $(COREUTILS_ELFS)

.PHONY: weston-i915-iso
weston-i915-iso: $(WESTON_DIR)/i915.iso

I915_GUC_FW ?= /usr/lib/firmware/i915/mtl_guc_70.bin.zst
I915_PANEL_EDID ?=
I915_GUC_LICENSE ?= /usr/share/licenses/linux-firmware-intel/LICENSE.i915
.PHONY: weston-i915-guc-iso
weston-i915-guc-iso: $(WESTON_DIR)/i915-guc.iso
$(WESTON_DIR)/i915-guc.iso: $(I915_GUC_FW) $(I915_GUC_LICENSE) $(I915_PANEL_EDID) check-i915

$(WESTON_DIR)/i915.iso $(WESTON_DIR)/i915-guc.iso: $(WESTON_DIR)/check.iso Makefile
	@set -eu; tree=$$(mktemp -d '$(WESTON_DIR)/i915.XXXXXX'); \
	image=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -rf "$$tree"; rm -f "$$image"' EXIT HUP INT TERM; \
	cp -r $(WESTON_DIR)/iso/EFI $(WESTON_DIR)/iso/boot "$$tree/"; \
	if [ '$(@F)' = i915-guc.iso ]; then \
		zstd -dc -- '$(I915_GUC_FW)' > "$$tree/boot/mtl_guc_70.bin"; \
		$(BUILD_DIR)/test-i915-guc "$$tree/boot/mtl_guc_70.bin"; \
		cp '$(I915_GUC_LICENSE)' "$$tree/boot/LICENSE.i915"; \
		if [ -n '$(I915_PANEL_EDID)' ]; then \
			cat -- '$(I915_PANEL_EDID)' > "$$tree/boot/panel.edid"; \
			test "$$(wc -c < "$$tree/boot/panel.edid")" = 256; \
		fi; \
	fi; \
	{ printf 'timeout: no\n'; \
	  entry() { \
	    printf '/Weston Live (Intel 7d51 %s)\n' "$$1"; \
	    printf '    protocol: limine\n    path: boot():/boot/kernel.elf\n'; \
	    printf '    module_path: boot():/boot/initramfs.cpio\n    module_string: initramfs\n'; \
	    printf '    module_path: boot():/boot/root.img\n    module_string: live-root\n'; \
	    printf '    resolution: 3120x2080x32\n'; \
	    if [ '$(@F)' = i915-guc.iso ]; then \
	      printf '    module_path: boot():/boot/mtl_guc_70.bin\n    module_string: i915/mtl_guc_70.bin\n'; \
	      if [ -n '$(I915_PANEL_EDID)' ]; then \
	        printf '    module_path: boot():/boot/panel.edid\n    module_string: i915/panel.edid\n'; \
	      fi; \
	    fi; \
	    printf '    cmdline: %s\n' "$$2"; \
	  }; \
	  if [ '$(@F)' = i915-guc.iso ]; then \
		entry 'GuC BCS0 + vblank MSI$(if $(WESTON_IWL_MODULE), + wlan0), may hang' 'i915=bcs-present i915_irq=msi$(if $(WESTON_IWL_MODULE), iwl-wlan)'; \
		entry 'GuC BCS0 polling, may hang' 'i915=bcs-present'; \
	  else \
		entry 'display probe$(if $(WESTON_IWL_MODULE), + wlan0)' 'i915=probe$(if $(WESTON_IWL_MODULE), iwl-wlan)'; \
	  fi; } > "$$tree/limine.conf"; \
	$(XORRISO) -as mkisofs -R -r -J --efi-boot boot/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label "$$tree" -o "$$image"; \
	mv "$$image" "$@"

weston-check: check-ovmf weston-iso
	python3 src/user/weston/check.py

.PHONY: weston-bcs-check weston-bcs-polling-check
weston-bcs-polling-check: check-ovmf weston-i915-guc-iso
	python3 src/user/weston/check.py --bcs-polling

weston-bcs-check: check-ovmf weston-i915-guc-iso
	python3 src/user/weston/check.py --bcs-present

# Keep the test-only card wrapper out of both distributable ISO trees.
.PHONY: weston-drm-check weston-flip-check
weston-drm-check: WESTON_TEST_KIND := drm
weston-drm-check: WESTON_TEST_WRAP := --wrap=i915_compose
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
