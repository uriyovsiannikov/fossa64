RTLD := $(BUILD_DIR)/ld-fossa64.so.1
SHARED_LIBC := $(LIBC_BUILD_DIR)/libc.so.1
DYNAMIC_CRT := $(LIBC_BUILD_DIR)/Scrt1.o
# legacy archives containing absolute relocations need dynamic ET_EXEC
LINK_FLAGS := $(file <src/mk/dynamic.flags)
DYNAMIC_EXEC_FLAGS := $(LINK_FLAGS) -no-pie
DYNAMIC_FLAGS := $(LINK_FLAGS) -pie

$(DYNAMIC_CRT): $(LIBC_ARCHIVE)
	@test -f $@

$(RTLD): src/user/rtld/start.S src/user/rtld/rtld.c src/user/thirdparty/musl/fossa64/overlay/raw.s $(LIBC_ARCHIVE) src/user/Makefile
	$(CC) $(LIBC_CFLAGS) -fPIC -fvisibility=hidden -nostdlib -pie \
		-Wl,--no-dynamic-linker,-z,defs,-z,noexecstack,--build-id=none \
		$(filter %.c %.S %.s,$^) -o $@
	@if readelf -r $@ | grep -q R_X86; then echo "rtld requires self relocation"; exit 1; fi

$(SHARED_LIBC): src/user/rtld/libc.c src/mk/dynamic.flags $(LIBC_ARCHIVE) src/user/Makefile
	$(CC) $(LIBC_CFLAGS) -fPIC -nostdlib -shared -Wl,-Bsymbolic-functions,--hash-style=both,-soname,libc.so.1,-z,defs \
		$< -Wl,--whole-archive $(LIBC_ARCHIVE) -Wl,--no-whole-archive -lgcc -o $@

$(BUILD_DIR)/user_init.o: src/user/init/init.c $(BUILD_DIR)/fossa64_logo.h \
		src/user/init/service.h $(LIBC_ARCHIVE) | $(BUILD_DIR)
	$(CC) $(LIBC_CFLAGS) -I$(BUILD_DIR) -Isrc/user -c $< -o $@

$(BUILD_DIR)/service.o: src/user/init/service.c src/user/init/service.h \
		$(LIBC_ARCHIVE) src/include/abi/exec.h | $(BUILD_DIR)
	$(CC) $(LIBC_CFLAGS) -Isrc/user -c $< -o $@

$(BUILD_DIR)/doas.o: src/user/doas/doas.c | $(BUILD_DIR)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/coreutils/doas.elf: $(BUILD_DIR)/doas.o $(DYNAMIC_CRT) \
		$(SHARED_LIBC) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		$(BUILD_DIR)/doas.o $(SHARED_LIBC) -o $@

$(BUILD_DIR)/svctl.o: src/user/init/svctl.c src/user/init/service.h | $(BUILD_DIR)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/coreutils/svctl.elf: $(BUILD_DIR)/svctl.o $(DYNAMIC_CRT) \
		$(SHARED_LIBC) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		$(BUILD_DIR)/svctl.o $(SHARED_LIBC) -o $@

$(BUILD_DIR)/user_shell.o: src/user/shell/shell.c src/include/abi/exec.h $(LIBC_ARCHIVE) | $(BUILD_DIR)
	$(CC) $(LIBC_CFLAGS) -Isrc/user -c $< -o $@

# utilities using the public POSIX runtime need libc startup and headers
POSIX_COREUTILS := ls ln mv readlink fallocate defrag fstrim rm uname sleep tail cat head wc stat which pwd mkdir kill nice renice basename dirname echo clear seq touch true false host ifconfig ping ps top uptime vmstat iostat lockstat kldload kldunload poweroff reboot pccrun
$(BUILD_DIR)/coreutils/lockstat.o: src/include/abi/sysctl.h
$(BUILD_DIR)/coreutils/uptime.o $(BUILD_DIR)/coreutils/top.o: src/user/coreutils/uptime.h

DEVICECONF_COREUTILS := cpuconf usbconf pciconf blkconf netconf kldstat
$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .o,$(DEVICECONF_COREUTILS) deviceconf)): $(BUILD_DIR)/coreutils/%.o: src/user/coreutils/%.c src/user/coreutils/deviceconf.h $(LIBC_ARCHIVE) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .elf,$(DEVICECONF_COREUTILS))): $(BUILD_DIR)/coreutils/%.elf: $(BUILD_DIR)/coreutils/%.o $(BUILD_DIR)/coreutils/deviceconf.o $(DYNAMIC_CRT) $(SHARED_LIBC) src/user/Makefile
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) $< $(BUILD_DIR)/coreutils/deviceconf.o $(SHARED_LIBC) -lgcc -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .o,$(POSIX_COREUTILS))): $(BUILD_DIR)/coreutils/%.o: src/user/coreutils/%.c $(LIBC_ARCHIVE) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .elf,$(POSIX_COREUTILS))): $(BUILD_DIR)/coreutils/%.elf: $(BUILD_DIR)/coreutils/%.o $(DYNAMIC_CRT) $(SHARED_LIBC) src/user/Makefile
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) $< $(SHARED_LIBC) -lgcc -o $@

$(BUILD_DIR)/init.elf: $(LIBC_BUILD_DIR)/crt1.o \
        $(BUILD_DIR)/user_init.o $(BUILD_DIR)/service.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o \
		$(BUILD_DIR)/user_init.o $(BUILD_DIR)/service.o $(LIBC_ARCHIVE) -o $@

$(BUILD_DIR)/shell.elf: $(DYNAMIC_CRT) $(SHARED_LIBC) \
		$(BUILD_DIR)/user_shell.o src/user/Makefile
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		$(BUILD_DIR)/user_shell.o $(SHARED_LIBC) -o $@

$(BUILD_DIR)/rescue-sh.elf: $(BUILD_DIR)/user_shell.o $(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o $< $(LIBC_ARCHIVE) -o $@

RUNTIME_FILES := $(RTLD) $(SHARED_LIBC) $(BUILD_DIR)/rescue-sh.elf

$(BUILD_DIR)/populate_root: $(wildcard src/kernel/fs/silliconfs/*.h) src/tools/populate_root.c src/kernel/fs/vfs/vfs.c \
		$(SFS_SOURCES) src/kernel/proc/fd.c src/include/kernel/vfs.h \
		src/include/kernel/silliconfs.h src/user/Makefile src/mk/common.mk | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DKERNEL_SPINLOCK_HOST_TEST $(ROOT_UTILITY_FLAGS) -Isrc/include -Isrc/limine \
		src/tools/populate_root.c src/kernel/fs/vfs/vfs.c $(SFS_SOURCES) \
		src/kernel/proc/fd.c -o $@

NCURSES_SOURCE := src/user/thirdparty/ncurses
NCURSES_DIR := $(BUILD_DIR)/ncurses/target
NCURSES_ARCHIVE := $(NCURSES_DIR)/lib/libncurses.a

$(NCURSES_ARCHIVE): $(NCURSES_SOURCE)/ncurses-6.5.tar.gz $(NCURSES_SOURCE)/build.sh \
		$(LIBC_ARCHIVE) $(LIBC_BUILD_DIR)/crt1.o src/user/c_linker.ld
	+sh $(NCURSES_SOURCE)/build.sh
	touch $@

# optional CA for a private HTTPS package repository
PKG_CA_CERT ?=

# optional local directory with the uncompressed Intel image and its notice
IWL_FW_DIR ?=
IWL_PNVM = $(if $(IWL_FW_DIR),$(wildcard $(IWL_FW_DIR)/iwlwifi-bz-b0-hr-b0.pnvm))
IWL_FW_FILES = $(if $(IWL_FW_DIR),$(addprefix $(IWL_FW_DIR)/,iwlwifi-bz-b0-hr-b0-100.ucode LICENCE.iwlwifi_firmware))

SERVICE_CONFIGS ?= $(wildcard src/user/init/*.conf)

PSC_POLICIES := $(addprefix $(BUILD_DIR)/pcc/,netcalls.psc localipc.psc readopen.psc reader.psc)

$(BUILD_DIR)/coreutils/pcc-check.elf: $(PCC_CHECK_INPUTS) $(DYNAMIC_CRT) $(SHARED_LIBC) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(PCC_CHECK_FLAGS) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		$(filter %.c,$^) $(SHARED_LIBC) -lgcc -o $@

$(BUILD_DIR)/pcc/%.psc: src/user/pcc/%.filter src/tools/packers/pcc.py \
		src/include/abi/syscall_list.h $(BUILD_DIR)/pcc-check
	@mkdir -p $(@D)
	$(call assemble_checked_policy,--syscalls,,$<,$@)

# link an independent copy of cat with a mandatory PSC. keep plain cat
# available as a control and for callers that require ordinary permissions
$(BUILD_DIR)/pcc/reader-note.o: src/user/pcc/note.S $(BUILD_DIR)/pcc/reader.psc src/include/abi/pcc.h
	$(CC) -Isrc/include -DPCC_POLICY='"$(BUILD_DIR)/pcc/reader.psc"' -c $< -o $@

$(BUILD_DIR)/coreutils/pcccat.elf: $(BUILD_DIR)/coreutils/cat.o $(BUILD_DIR)/pcc/reader-note.o \
		$(DYNAMIC_CRT) $(SHARED_LIBC) src/user/Makefile $(BUILD_DIR)/pcc-check
	@set -eu; tmp=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -f "$$tmp"' EXIT HUP INT TERM; \
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) $< $(BUILD_DIR)/pcc/reader-note.o $(SHARED_LIBC) -lgcc -o "$$tmp"; \
	$(BUILD_DIR)/pcc-check --requires $(BUILD_DIR)/pcc/reader.psc --elf "$$tmp"; \
	chmod 755 "$$tmp"; mv -f "$$tmp" '$@'

ROOT_PAYLOAD = $(RUNTIME_FILES) $(BUILD_DIR)/kernel-boot.elf $(BUILD_DIR)/initramfs.cpio \
		src/limine/BOOTX64.EFI $(BUILD_DIR)/init.elf $(BUILD_DIR)/shell.elf \
		$(MODULE_OBJECTS) $(IWL_FW_FILES) $(IWL_PNVM) \
		$(SERVICE_CONFIGS) $(PKG_CA_CERT) $(BUILD_DIR)/coreutils/svctl.elf $(BUILD_DIR)/scinstall/scinstall.elf \
		src/user/thirdparty/mbedtls/fossa64/ca-certificates.crt \
		$(PSC_POLICIES) $(COREUTILS_ELFS)

# use the kernel's main image parser, including PT_INTERP and PSC checks,
# for every executable shipped in the guest. the example launch policy is
# only an input to the host checker and is never applied to the root image
ROOT_PROGRAMS := $(filter-out $(BUILD_DIR)/kernel-boot.elf,$(filter %.elf,$(ROOT_PAYLOAD)))
.PHONY: check-pcc-userspace
check-pcc-all: check-pcc-userspace
check-pcc-userspace: $(ROOT_PROGRAMS) $(BUILD_DIR)/pcc/netcalls.psc $(BUILD_DIR)/pcc-check
	@set -e; for program in $(ROOT_PROGRAMS); do \
		$(BUILD_DIR)/pcc-check --launch $(BUILD_DIR)/pcc/netcalls.psc "$$program" >/dev/null; \
	done; echo "PCC userspace: $(words $(ROOT_PROGRAMS)) Fossa64 executable images checked"

LIVE_ROOT_RESERVE_MIB ?= 128
ROOT_RESERVE_MIB ?= 256
# Match scinstall so a fresh root has room for the desktop and its icon theme.
ROOT_INODES ?= 16384
# rebuild when switching between images with and without local firmware
.PHONY: check-iwl-config
check-iwl-config:

$(BUILD_DIR)/iwl-config: check-iwl-config | $(BUILD_DIR)
	@printf '%s\n' '$(IWL_FW_DIR) $(IWL_PNVM)' | cmp -s - $@ || printf '%s\n' '$(IWL_FW_DIR) $(IWL_PNVM)' > $@

$(sort $(ROOT_IMAGE) $(LIVE_ROOT_IMAGE)): $(BUILD_DIR)/iwl-config $(ROOT_PAYLOAD) $(BUILD_DIR)/populate_root \
		src/user/Makefile src/tools/packers/mksilliconfs.py | $(BUILD_DIR)
	@set -eu; image_tmp=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -f "$$image_tmp"' EXIT HUP INT TERM; \
	python3 src/tools/packers/mksilliconfs.py "$$image_tmp" --inodes $(ROOT_INODES) \
		--reserve-mib $(if $(filter $(LIVE_ROOT_IMAGE),$@),$(LIVE_ROOT_RESERVE_MIB),$(ROOT_RESERVE_MIB)) \
		--size-from $(foreach file,$(ROOT_PAYLOAD),'$(file)'); \
	$(BUILD_DIR)/populate_root "$$image_tmp" $(BUILD_DIR)/init.elf \
		$(BUILD_DIR)/shell.elf --runtime $(RUNTIME_FILES) \
		$(if $(PKG_CA_CERT),--pkg-ca '$(PKG_CA_CERT)') \
		--boot-files src/limine/BOOTX64.EFI $(BUILD_DIR)/kernel-boot.elf $(BUILD_DIR)/initramfs.cpio \
		$(if $(IWL_FW_FILES),--iwl-firmware $(IWL_FW_FILES)) $(if $(IWL_PNVM),--iwl-pnvm $(IWL_PNVM)) \
		$(foreach module,$(MODULE_OBJECTS),--module $(module)) \
		$(foreach policy,$(PSC_POLICIES),--pcc-policy $(policy)) \
		--svctl $(BUILD_DIR)/coreutils/svctl.elf --scinstall $(BUILD_DIR)/scinstall/scinstall.elf \
		$(foreach config,$(SERVICE_CONFIGS),--service '$(config)') --coreutils $(COREUTILS_ELFS); \
	mv -f "$$image_tmp" '$@'

$(BUILD_DIR)/storage/%.o: src/user/storage/%.c src/user/storage/storage.h | $(BUILD_DIR)
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/storage/esp.o: src/include/common/uuid.h

$(BUILD_DIR)/coreutils/newfs_silliconfs.o: src/user/coreutils/newfs_silliconfs.c src/user/storage/storage.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/coreutils/newfs_silliconfs.elf: $(BUILD_DIR)/coreutils/newfs_silliconfs.o \
		$(BUILD_DIR)/storage/newfs.o $(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o \
		$(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o \
		$(BUILD_DIR)/coreutils/newfs_silliconfs.o $(BUILD_DIR)/storage/newfs.o \
		$(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o $(LIBC_ARCHIVE) -o $@

$(BUILD_DIR)/coreutils/gpart.o: src/user/coreutils/gpart.c src/user/storage/storage.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/coreutils/gpart.elf: $(BUILD_DIR)/coreutils/gpart.o \
		$(BUILD_DIR)/storage/gpt_write.o $(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o \
		$(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o \
		$(BUILD_DIR)/coreutils/gpart.o $(BUILD_DIR)/storage/gpt_write.o \
		$(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o $(LIBC_ARCHIVE) -o $@

$(BUILD_DIR)/coreutils/installboot.o: src/user/coreutils/installboot.c src/user/storage/storage.h src/include/common/uuid.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/storage/reboot.efi: ACTION := 0
$(BUILD_DIR)/storage/shutdown.efi: ACTION := 2
$(BUILD_DIR)/storage/%.efi: src/user/storage/power.S src/user/Makefile
	mkdir -p $(@D)
	$(CC) -c -DACTION=$(ACTION) $< -o $@.o
	$(LD) -mi386pep --subsystem 10 -e efi_main --no-insert-timestamp -s -o $@ $@.o

$(BUILD_DIR)/storage/actions.o: $(BUILD_DIR)/storage/reboot.efi $(BUILD_DIR)/storage/shutdown.efi
	cd $(@D) && $(LD) -r -b binary reboot.efi shutdown.efi -o actions.o

$(BUILD_DIR)/coreutils/installboot.elf: $(BUILD_DIR)/coreutils/installboot.o $(BUILD_DIR)/storage/actions.o \
		$(BUILD_DIR)/storage/esp.o $(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o \
		$(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o \
		$(BUILD_DIR)/coreutils/installboot.o $(BUILD_DIR)/storage/actions.o $(BUILD_DIR)/storage/esp.o \
		$(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o $(LIBC_ARCHIVE) -o $@

include src/user/pkg/Makefile

$(BUILD_DIR)/coreutils/sysupgrade.o: src/user/coreutils/sysupgrade.c \
		src/user/storage/storage.h $(PKG_HEADERS) src/include/common/uuid.h \
		src/include/abi/disk.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -Isrc/user $(PKG_TLS_FLAGS) -c $< -o $@

SYSUPGRADE_PKG_OBJECTS := $(BUILD_DIR)/pkg/http.o $(BUILD_DIR)/pkg/tls.o \
	$(BUILD_DIR)/pkg/format.o $(BUILD_DIR)/pkg/sha256.o
$(BUILD_DIR)/coreutils/sysupgrade.elf: $(BUILD_DIR)/coreutils/sysupgrade.o \
		$(BUILD_DIR)/storage/esp_update.o $(BUILD_DIR)/storage/esp.o \
		$(BUILD_DIR)/storage/encoding.o $(BUILD_DIR)/storage/device.o \
		$(SYSUPGRADE_PKG_OBJECTS) $(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) \
		$(BUILD_DIR)/mbedtls/.pkg-ready src/user/c_linker.ld
	$(CC) -nostdlib -static -no-pie -Wl,--build-id=none -Wl,-z,noexecstack \
		-Wl,-T,src/user/c_linker.ld $(LIBC_BUILD_DIR)/crt1.o \
		$(BUILD_DIR)/coreutils/sysupgrade.o $(BUILD_DIR)/storage/esp_update.o \
		$(BUILD_DIR)/storage/esp.o $(BUILD_DIR)/storage/encoding.o \
		$(BUILD_DIR)/storage/device.o $(SYSUPGRADE_PKG_OBJECTS) \
		-Wl,--start-group $(PKG_TLS_LIBS) $(LIBC_ARCHIVE) \
		-Wl,--end-group -lgcc -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .o,mount umount sync)): $(BUILD_DIR)/coreutils/%.o: src/user/coreutils/%.c
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .elf,mount umount sync)): $(BUILD_DIR)/coreutils/%.elf: $(BUILD_DIR)/coreutils/%.o $(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE)
	$(LD) $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o $< $(LIBC_ARCHIVE) -o $@

$(BUILD_DIR)/scinstall/efi.o: src/user/scinstall/efi.c src/user/storage/storage.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/scinstall/dual.o: src/user/scinstall/dual.c src/user/scinstall/dual.h src/user/storage/storage.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/scinstall/scinstall.o: src/user/scinstall/scinstall.c src/user/scinstall/dual.h src/user/scinstall/ui.h src/user/storage/storage.h src/user/storage/install_copy.h src/include/common/uuid.h
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/scinstall/ui.o: src/user/scinstall/ui.c src/user/scinstall/ui.h src/user/scinstall/dual.h src/user/storage/storage.h $(NCURSES_ARCHIVE)
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -I$(NCURSES_DIR)/include -c $< -o $@

SCINSTALL_OBJECTS := $(BUILD_DIR)/storage/esp.o $(BUILD_DIR)/scinstall/efi.o $(BUILD_DIR)/scinstall/dual.o $(BUILD_DIR)/scinstall/scinstall.o $(BUILD_DIR)/scinstall/ui.o \
	$(addprefix $(BUILD_DIR)/storage/,install_copy.o encoding.o device.o gpt_write.o newfs.o)

$(BUILD_DIR)/scinstall/scinstall.elf: $(SCINSTALL_OBJECTS) \
		$(NCURSES_ARCHIVE) $(LIBC_BUILD_DIR)/crt1.o $(LIBC_ARCHIVE) src/user/c_linker.ld
	$(CC) -nostdlib -static -no-pie -Wl,--build-id=none -Wl,-z,noexecstack \
		-Wl,-T,src/user/c_linker.ld $(LIBC_BUILD_DIR)/crt1.o $(SCINSTALL_OBJECTS) \
		-Wl,--start-group $(NCURSES_ARCHIVE) $(LIBC_ARCHIVE) -Wl,--end-group -lgcc -o $@

$(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .o,mount umount sync)): $(LIBC_ARCHIVE) src/mk/common.mk

include src/user/rtld/check.mk

$(BUILD_DIR)/coreutils/iw.elf: src/user/coreutils/iw.c src/include/abi/wlan.h $(DYNAMIC_CRT) $(SHARED_LIBC) $(BUILD_DIR)/mbedtls/.pkg-ready
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(PKG_TLS_FLAGS) -c $< -o $(@:.elf=.o)
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) $(@:.elf=.o) $(BUILD_DIR)/mbedtls/libmbedcrypto.a $(SHARED_LIBC) -lgcc -o $@

# Build the offline checker from the same validation code as the kernel.
SFS_DIR := src/kernel/fs/silliconfs
FSCK_MODULES := sfs_extent sfs_journal sfs_disk sfs_alloc sfs_cache sfs_io sfs_validate sfs_recovery
FSCK_SOURCES := $(addprefix $(SFS_DIR)/,$(addsuffix .c,$(FSCK_MODULES)))
FSCK_FLAGS := -I$(SFS_DIR) -DKERNEL_SPINLOCK_HOST_TEST -ffunction-sections
$(BUILD_DIR)/fsck_silliconfs: src/user/coreutils/fsck_silliconfs.c $(FSCK_SOURCES) \
		$(SFS_DIR)/sfs_internal.h src/include/kernel/silliconfs.h src/user/Makefile | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
		-Isrc/include $(FSCK_FLAGS) $< $(FSCK_SOURCES) -Wl,--gc-sections -o $@

FSCK_OBJECTS := $(addprefix $(BUILD_DIR)/fsck/,$(addsuffix .o,$(FSCK_MODULES)))
$(FSCK_OBJECTS): $(BUILD_DIR)/fsck/%.o: $(SFS_DIR)/%.c $(SFS_DIR)/sfs_internal.h \
		src/include/kernel/silliconfs.h $(LIBC_ARCHIVE) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(FSCK_FLAGS) -c $< -o $@

$(BUILD_DIR)/coreutils/fsck_silliconfs.o: src/user/coreutils/fsck_silliconfs.c \
		$(SFS_DIR)/sfs_internal.h src/user/storage/storage.h $(LIBC_ARCHIVE) src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(FSCK_FLAGS) -DSFS_NATIVE -c $< -o $@

$(BUILD_DIR)/coreutils/fsck_silliconfs.elf: $(BUILD_DIR)/coreutils/fsck_silliconfs.o \
		$(FSCK_OBJECTS) $(BUILD_DIR)/storage/device.o $(LIBC_BUILD_DIR)/crt1.o \
		$(LIBC_ARCHIVE) src/user/c_linker.ld
	$(LD) $(USER_C_LDFLAGS) --gc-sections $(LIBC_BUILD_DIR)/crt1.o $< \
		$(FSCK_OBJECTS) $(BUILD_DIR)/storage/device.o $(LIBC_ARCHIVE) -o $@
