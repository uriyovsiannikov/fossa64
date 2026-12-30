.PHONY: musl musl-check
musl: $(LIBC_ARCHIVE) $(RTLD) $(SHARED_LIBC)
musl-check: $(BUILD_DIR)/coreutils/iostat.elf $(BUILD_DIR)/coreutils/vmstat.elf $(BUILD_DIR)/coreutils/uptime.elf $(BUILD_DIR)/coreutils/top.elf $(BUILD_DIR)/coreutils/ps.elf $(BUILD_DIR)/coreutils/nice.elf $(BUILD_DIR)/coreutils/renice.elf $(RUNTIME_FILES) $(NCURSES_ARCHIVE) $(BUILD_DIR)/modules/e1000.ko musl $(BUILD_DIR)/kernel.elf $(BUILD_DIR)/populate_root $(BUILD_DIR)/shell.elf $(BUILD_DIR)/initramfs.cpio
	printf '%s\n' '#if !defined(__Fossa64__) || !defined(FOSSA64)' \
		'#error missing Fossa64 target definitions' '#endif' '#include <sys/fossa64.h>' | \
		$(BUILD_DIR)/musl/sysroot/bin/musl-gcc -Werror -fsyntax-only -x c -
	python3 $(MUSL_PORT)/check.py
	MUSL_CHECK_SHARED=1 python3 $(MUSL_PORT)/check.py

MUSL_PORT := src/user/thirdparty/musl/fossa64
MUSL_INPUTS := $(shell find src/user/thirdparty/musl -type f)
$(LIBC_BUILD_DIR)/libc.a: $(MUSL_INPUTS) $(wildcard src/include/abi/*.h)
	+CC="$(CC)" sh $(MUSL_PORT)/build.sh
	@touch $@

$(LIBC_BUILD_DIR)/crt1.o: $(LIBC_BUILD_DIR)/libc.a
	@test -f $@

# ensure generated musl headers exist before compiling user C programs
$(BUILD_DIR)/service.o $(BUILD_DIR)/doas.o $(BUILD_DIR)/svctl.o: $(LIBC_ARCHIVE) src/mk/common.mk src/user/Makefile
$(BUILD_DIR)/coreutils/%.o $(BUILD_DIR)/storage/%.o $(BUILD_DIR)/scinstall/%.o $(BUILD_DIR)/pkg/%.o: $(LIBC_ARCHIVE) src/mk/common.mk src/user/Makefile

$(BUILD_DIR)/user_init.o: $(LIBC_ARCHIVE) src/mk/common.mk

MUSL_USER_OBJECTS := $(foreach dir,coreutils storage scinstall pkg,\
 $(addprefix $(BUILD_DIR)/$(dir)/,$(notdir $(patsubst %.c,%.o,$(wildcard src/user/$(dir)/*.c)))))
$(MUSL_USER_OBJECTS): $(LIBC_ARCHIVE) src/mk/common.mk

src/build/musl/sysroot/include/%: $(LIBC_ARCHIVE)
	@test -f $@

.PHONY: musl-system-check
musl-system-check: live-iso
	python3 src/user/thirdparty/musl/fossa64/system-check.py
