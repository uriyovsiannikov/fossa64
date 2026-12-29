PCC_TEST_PYTHON := PYTHONPATH=src/tools python3 -B
PCC_TEST_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -Isrc/include $(PCC_TEST_EXTRA)

# Use the fixture expected by the e1000 probes even when boot checks reach
# the shared image prerequisites first. All guests use disposable roots.
.PHONY: check-pcc-all
check-pcc-all: override PCC_SOURCE := src/kernel/net/core/ethernet.filter
check-pcc-all: check-pcc check-pcc-native check-pcc-boot check-pcc-native-boot \
		check-pcc-net check-pcc-native-net check-pcc-seal check-pcc-services check-pcc-init check-pcc-disk \
		musl-check musl-system-check

.PHONY: check-pcc-sanitize
check-pcc-sanitize:
	$(MAKE) BUILD_DIR="$(BUILD_DIR)/pcc-sanitize" \
		PCC_TEST_EXTRA="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie" \
		check-pcc check-pcc-native

.PHONY: check-pcc
check-pcc: $(BUILD_DIR)/pcc-check | $(BUILD_DIR)
	$(PCC_TEST_PYTHON) tests/pcc/test_pcc.py
	$(PCC_TEST_PYTHON) tests/pcc/test_pcc_check.py $(BUILD_DIR)/pcc-check
	python3 src/tools/packers/pcc.py src/kernel/net/core/ethernet.filter $(BUILD_DIR)/test.pcc
	$(CC) $(PCC_TEST_CFLAGS) \
		$(addprefix src/kernel/net/core/,test_pcc.c pcc.c netdev.c netbuf.c) \
		src/kernel/core/pcc/program.c -o $(BUILD_DIR)/test-pcc
	$(BUILD_DIR)/test-pcc $(BUILD_DIR)/test.pcc
	$(CC) $(PCC_TEST_CFLAGS) -pthread \
		src/kernel/net/core/test_pcc_publication.c src/kernel/net/core/pcc.c \
		src/kernel/core/pcc/program.c -o $(BUILD_DIR)/test-pcc-publication
	$(BUILD_DIR)/test-pcc-publication
	$(CC) $(PCC_TEST_CFLAGS) \
		src/kernel/net/core/test_pcc_contract.c src/kernel/core/pcc/program.c \
		-o $(BUILD_DIR)/test-pcc-contract
	$(BUILD_DIR)/test-pcc-contract
	$(CC) $(PCC_TEST_CFLAGS) \
		src/kernel/core/pcc/test_syscalls.c src/kernel/core/pcc/syscalls.c \
		src/kernel/core/pcc/program.c -o $(BUILD_DIR)/test-pcc-syscalls
	$(BUILD_DIR)/test-pcc-syscalls
	python3 src/tools/packers/pcc.py --syscalls src/user/pcc/readopen.filter $(BUILD_DIR)/test-open.psc
	$(CC) $(PCC_TEST_CFLAGS) \
		$(addprefix src/kernel/core/pcc/,test_arguments.c syscalls.c program.c) \
		-o $(BUILD_DIR)/test-pcc-args
	$(BUILD_DIR)/test-pcc-args $(BUILD_DIR)/test-open.psc
	$(CC) $(PCC_TEST_CFLAGS) \
		$(addprefix src/kernel/core/pcc/,test_refinement.c syscalls.c program.c) \
		-o $(BUILD_DIR)/test-pcc-refinement
	$(BUILD_DIR)/test-pcc-refinement
	$(CC) $(PCC_TEST_CFLAGS) \
		$(addprefix src/kernel/core/pcc/,test_notes.c notes.c syscalls.c program.c) \
		-o $(BUILD_DIR)/test-pcc-notes
	$(BUILD_DIR)/test-pcc-notes
	$(CC) $(PCC_TEST_CFLAGS) src/kernel/mm/test_pcc_paging.c -o $(BUILD_DIR)/test-pcc-paging
	$(BUILD_DIR)/test-pcc-paging
	$(CC) $(PCC_TEST_CFLAGS) -Isrc/limine -DKERNEL_SPINLOCK_HOST_TEST \
		src/kernel/mm/test_pcc_pmm.c src/kernel/mm/pmm.c src/kernel/core/boot/boot.c \
		-o $(BUILD_DIR)/test-pcc-pmm
	$(BUILD_DIR)/test-pcc-pmm
	$(CC) $(PCC_TEST_CFLAGS) -Isrc/limine \
		src/kernel/core/boot/test_pcc_options.c src/kernel/core/boot/boot.c \
		-o $(BUILD_DIR)/test-pcc-options
	$(BUILD_DIR)/test-pcc-options

.PHONY: check-pcc-native
check-pcc-native: | $(BUILD_DIR)
	$(CC) $(PCC_TEST_CFLAGS) \
		src/kernel/module/test_pcc_native.c src/kernel/module/pcc_native.c \
		src/kernel/net/core/pcc.c src/kernel/core/pcc/program.c -o $(BUILD_DIR)/test-pcc-native
	$(PCC_TEST_PYTHON) tests/pcc/test_pcc_native.py $(BUILD_DIR)/test-pcc-native

.PHONY: check-pcc-boot check-pcc-native-boot
check-pcc-boot: check-ovmf pcc-iso
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc.iso $(BUILD_DIR)/rx.pcc

check-pcc-native-boot: check-ovmf pcc-native-iso
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-native.iso $(BUILD_DIR)/rx.pcc.ko

.PHONY: check-pcc-net check-pcc-native-net check-pcc-disk
check-pcc-net check-pcc-native-net check-pcc-disk: override PCC_SOURCE := src/kernel/net/core/ethernet.filter
check-pcc-disk: check-ovmf pcc-disk-iso pcc-native-disk-iso $(LIVE_ROOT_IMAGE)
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_net.py disk "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-disk.iso $(BUILD_DIR)/fossa64-pcc-native-disk.iso \
		$(LIVE_ROOT_IMAGE) $(PCC_CONTRACT)

check-pcc-net: check-ovmf pcc-iso
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_net.py live "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc.iso vm $(PCC_CONTRACT)

check-pcc-native-net: check-ovmf pcc-native-iso
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_net.py live "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-native.iso x86_64 $(PCC_CONTRACT)

$(BUILD_DIR)/pcc-seal-probe.elf: tests/pcc/pcc_seal_probe.c
$(BUILD_DIR)/pcc-service-probe.elf: tests/pcc/pcc_service_probe.c
$(BUILD_DIR)/pcc-seal-probe.elf $(BUILD_DIR)/pcc-service-probe.elf: $(LIBC_ARCHIVE) \
		src/user/thirdparty/musl/fossa64/linker.ld | $(BUILD_DIR)
	$(BUILD_DIR)/musl/sysroot/bin/musl-gcc -O2 -Wall -Wextra -Werror \
		-fno-stack-protector -mno-red-zone -Isrc/include -static -no-pie \
		-Wl,-T,src/user/thirdparty/musl/fossa64/linker.ld -Wl,--build-id=none $(filter %.c,$^) -o $@

.PHONY: check-pcc-seal check-pcc-services check-pcc-init
check-pcc-seal check-pcc-services check-pcc-init: check-ovmf $(BUILD_DIR)/kernel.elf \
		$(BUILD_DIR)/modules/e1000.ko $(BUILD_DIR)/populate_root $(BUILD_DIR)/shell.elf \
		$(BUILD_DIR)/initramfs.cpio $(BUILD_DIR)/ld-fossa64.so.1 \
		$(LIBC_BUILD_DIR)/libc.so.1 $(BUILD_DIR)/rescue-sh.elf
check-pcc-init:
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_init.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" "$(CC)"

check-pcc-seal: $(BUILD_DIR)/pcc-seal-probe.elf
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_seal.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/pcc-seal-probe.elf

check-pcc-services: $(BUILD_DIR)/pcc-service-probe.elf $(BUILD_DIR)/init.elf \
		$(BUILD_DIR)/coreutils/svctl.elf $(BUILD_DIR)/coreutils/cat.elf \
		$(BUILD_DIR)/coreutils/pcccat.elf $(BUILD_DIR)/pcc/localipc.psc
	$(PCC_TEST_PYTHON) tests/pcc/check_pcc_services.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/pcc-service-probe.elf
