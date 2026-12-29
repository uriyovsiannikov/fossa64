# Optional live desktop. Neither downloads nor the desktop runtime are
# prerequisites of the ordinary kernel, root, iso or Weston targets.
XFCE_PORT := src/user/xfce
XFCE_DIR := $(BUILD_DIR)/xfce
XFCE_ISO := $(XFCE_DIR)/fossa64-xfce.iso
XFCE_RUNTIME := $(XFCE_DIR)/ld-fossa64.so.1
XFCE_TOOLS := $(XFCE_DIR)/startxfce4 $(XFCE_DIR)/iceauth
XFCE_SERVER := $(XFCE_DIR)/Xfossa $(XFCE_DIR)/fossa.xkm
XFCE_CC := $(BUILD_DIR)/musl/sysroot/bin/musl-gcc
XFCE_ACCEL ?= $(if $(shell test -r /dev/kvm && test -w /dev/kvm && echo yes),kvm,tcg)
XFCE_CPU = $(if $(filter kvm,$(XFCE_ACCEL)),host,$(QEMU_CPU))

.PHONY: xfce-deps xorg xfce xfce-iso run-xfce xfce-check
xfce-deps: $(XFCE_DIR)/sysroot.ready
xorg: $(XFCE_SERVER) $(XFCE_RUNTIME)
xfce: $(XFCE_DIR)/stage.ready $(XFCE_RUNTIME)
xfce-iso: $(XFCE_ISO)

$(XFCE_DIR):
	mkdir -p "$@"

$(XFCE_DIR)/sysroot.ready: $(XFCE_PORT)/sources $(XFCE_PORT)/fetch.py | $(XFCE_DIR)
	python3 $(XFCE_PORT)/fetch.py
	touch "$@"

$(XFCE_RUNTIME): $(XFCE_PORT)/loader.sh $(XFCE_PORT)/loader.patch $(XFCE_PORT)/desktop.patch \
		$(LIBC_ARCHIVE) | $(XFCE_DIR)
	+sh $(XFCE_PORT)/loader.sh

$(XFCE_SERVER) &: $(XFCE_DIR)/sysroot.ready $(XFCE_PORT)/xserver.sh \
		$(XFCE_PORT)/xserver.patch $(XFCE_PORT)/fossa.c $(LIBC_ARCHIVE) $(SHARED_LIBC)
	bash $(XFCE_PORT)/xserver.sh

$(XFCE_DIR)/core.ready: $(XFCE_DIR)/sysroot.ready $(XFCE_PORT)/core.py $(LIBC_ARCHIVE) $(SHARED_LIBC)
	python3 $(XFCE_PORT)/core.py
	touch "$@"

$(XFCE_DIR)/xfce4-terminal: $(XFCE_DIR)/core.ready $(XFCE_PORT)/terminal.sh \
		$(XFCE_PORT)/terminal.patch $(LIBC_ARCHIVE) $(SHARED_LIBC)
	bash $(XFCE_PORT)/terminal.sh

$(XFCE_TOOLS): $(XFCE_DIR)/%: $(XFCE_PORT)/%.c $(LIBC_ARCHIVE) $(SHARED_LIBC) | $(XFCE_DIR)
	$(XFCE_CC) -O2 -Wall -Wextra -Werror "$<" -o "$@"

XFCE_USR := $(XFCE_DIR)/sysroot/usr
$(XFCE_DIR)/libgiofossa.so: $(XFCE_PORT)/monitor.c $(XFCE_DIR)/sysroot.ready \
		$(LIBC_ARCHIVE) $(SHARED_LIBC)
	tar -C $(XFCE_DIR) -xf $(XFCE_DIR)/glib-2.84.4.tar.xz \
		glib-2.84.4/gio/glocalfilemonitor.h glib-2.84.4/gio/gunixmounts.h
	$(XFCE_CC) -O2 -fPIC -shared -Wall -Wextra -Werror -I$(XFCE_DIR)/glib-2.84.4/gio \
		-I$(XFCE_USR)/include/glib-2.0 -I$(XFCE_USR)/lib/glib-2.0/include \
		-L$(XFCE_USR)/lib "$<" -lgio-2.0 -lgobject-2.0 -lglib-2.0 -o "$@"

$(XFCE_DIR)/stage.ready: $(XFCE_SERVER) $(XFCE_TOOLS) $(XFCE_DIR)/xfce4-terminal \
		$(XFCE_DIR)/libgiofossa.so \
		$(XFCE_PORT)/stage.py $(XFCE_PORT)/session.conf $(XFCE_PORT)/fonts.conf \
		$(XFCE_PORT)/panel.xml $(XFCE_PORT)/Makefile
	python3 $(XFCE_PORT)/stage.py
	touch "$@"

$(XFCE_ISO): $(XFCE_DIR)/stage.ready $(XFCE_RUNTIME) $(XFCE_PORT)/iso.py \
		$(XFCE_PORT)/console.conf $(BUILD_DIR)/populate_root $(RUNTIME_FILES) \
		$(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio $(BUILD_DIR)/init.elf \
		$(BUILD_DIR)/shell.elf $(COREUTILS_ELFS) $(BUILD_DIR)/coreutils/svctl.elf \
		$(PSC_POLICIES) src/tools/packers/mksilliconfs.py \
		src/limine/BOOTX64.EFI src/limine/limine-uefi-cd.bin
	python3 $(XFCE_PORT)/iso.py "$@" --policies $(PSC_POLICIES) --utilities $(COREUTILS_ELFS)

run-xfce: check-ovmf xfce-iso
	$(QEMU) -accel $(XFCE_ACCEL) -cpu $(XFCE_CPU) -m 2048 -smp 2 -nic none \
		-drive if=pflash,format=raw,readonly=on,file="$(OVMF_CODE)" \
		-cdrom "$(XFCE_ISO)" -serial stdio

xfce-check: check-ovmf xfce-iso
	python3 $(XFCE_PORT)/check.py "$(XFCE_ISO)" "$(XFCE_ACCEL)" "$(XFCE_CPU)"
