# boot tests copy the live root, leaving the writable QEMU disk alone
.PHONY: nvme-check
nvme-check: check-ovmf iso $(LIVE_ROOT_IMAGE)
	python3 -B tests/storage/check_nvme.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64.iso" "$(LIVE_ROOT_IMAGE)"

OVMF_VARS ?= $(subst OVMF_CODE,OVMF_VARS,$(OVMF_CODE))
.PHONY: dual-check
dual-check: check-ovmf live-iso
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/user/storage tests/storage/test_esp.c \
		src/user/storage/esp.c src/user/storage/esp_update.c src/user/storage/encoding.c \
		-o $(BUILD_DIR)/test_esp
	$(BUILD_DIR)/test_esp
	python3 -B tests/storage/check_dual.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64-live.iso" "$(OVMF_VARS)"

.PHONY: gap-check
gap-check: check-ovmf live-iso
	python3 -B tests/storage/check_dual.py --gap "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64-live.iso" "$(OVMF_VARS)"

.PHONY: preinstall-check
preinstall-check: check-ovmf live-iso format-errors-check
	python3 -B tests/storage/check_preinstall.py "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64-live.iso" "$(OVMF_VARS)"

.PHONY: format-errors-check
format-errors-check: | $(BUILD_DIR)
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/user/storage tests/storage/test_format_errors.c \
		src/user/storage/esp.c src/user/storage/newfs.c src/user/storage/gpt_write.c src/user/storage/encoding.c \
		-o $(BUILD_DIR)/test_format_errors
	$(BUILD_DIR)/test_format_errors

# requires KVM with x2APIC support on the host
.PHONY: apic-check
apic-check: madt-check check-ovmf iso $(LIVE_ROOT_IMAGE)
	python3 -B tests/storage/check_nvme.py --apic "$(QEMU)" "$(OVMF_CODE)" \
		"$(BUILD_DIR)/fossa64.iso" "$(LIVE_ROOT_IMAGE)"

.PHONY: madt-check
madt-check: | $(BUILD_DIR)
	$(CC) -std=c11 -ffreestanding -ffunction-sections -fdata-sections \
		-Isrc/include -Isrc/limine -DFOSSA64_KERNEL \
		-isystem $(ACPICA_ROOT)/include -c src/kernel/arch/x86_64/firmware/acpi.c \
		-o $(BUILD_DIR)/test_acpi.o
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Wl,--gc-sections \
		tests/test_madt.c $(BUILD_DIR)/test_acpi.o -o $(BUILD_DIR)/test_madt
	$(BUILD_DIR)/test_madt

.PHONY: silliconfs-check
silliconfs-check: | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DKERNEL_SPINLOCK_HOST_TEST -Isrc/include -Isrc/limine tests/storage/test_silliconfs.c \
		-ffunction-sections -fdata-sections -Wl,--gc-sections src/kernel/fs/vfs/vfs.c \
		src/kernel/proc/fd.c $(SFS_SOURCES) -o $(BUILD_DIR)/test_silliconfs
	python3 src/tools/packers/mksilliconfs.py $(BUILD_DIR)/test_silliconfs.img --version 2 --blocks 16 --inodes 8
	$(BUILD_DIR)/test_silliconfs < $(BUILD_DIR)/test_silliconfs.img
	python3 src/tools/packers/mksilliconfs.py $(BUILD_DIR)/test_directory.img --version 2 --blocks 16 --inodes 32
	$(BUILD_DIR)/test_silliconfs --directory < $(BUILD_DIR)/test_directory.img
	python3 src/tools/packers/mksilliconfs.py $(BUILD_DIR)/test_journal.img --no-checksums --blocks 96 --inodes 32
	$(BUILD_DIR)/test_silliconfs --journal < $(BUILD_DIR)/test_journal.img
	python3 src/tools/packers/mksilliconfs.py $(BUILD_DIR)/test_crc.img --blocks 96 --inodes 32
	$(BUILD_DIR)/test_silliconfs --checksums < $(BUILD_DIR)/test_crc.img

.PHONY: fsck-check
fsck-check: $(BUILD_DIR)/fsck_silliconfs
	python3 -B tests/storage/check_fsck.py $<

silliconfs-check: fsck-check discard-check

.PHONY: discard-check
discard-check: | $(BUILD_DIR)
	$(HOST_CC) -DKERNEL_SPINLOCK_HOST_TEST -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/limine \
		tests/storage/test_discard.c src/kernel/fs/block/block.c \
		src/kernel/fs/block/block_silliconfs.c -o $(BUILD_DIR)/test_discard
	$(BUILD_DIR)/test_discard

.PHONY: trim-check writeback-check storage-dma-check
trim-check writeback-check storage-dma-check: check-ovmf musl $(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio \
		$(BUILD_DIR)/shell.elf $(BUILD_DIR)/populate_root $(BUILD_DIR)/fsck_silliconfs
	python3 -B tests/storage/check_trim.py "$(QEMU)" "$(OVMF_CODE)" "$(BUILD_DIR)" "$@"

.PHONY: heap-check heap-bench
heap-check heap-bench: $(BUILD_DIR)/test_heap
	$< $(if $(filter heap-bench,$@),--bench)

HEAP_SCHED_SRC := src/kernel/sched/witness.c tests/mm/test_sync.c src/kernel/sched/sync.c src/kernel/sched/scheduler.c src/kernel/arch/x86_64/context/context.S
$(BUILD_DIR)/test_heap: tests/mm/test_heap.c src/include/kernel/timer.h src/include/abi/sysctl.h src/include/kernel/spinlock.h src/include/kernel/witness.h src/kernel/sched/thread.h src/include/kernel/sync.h $(HEAP_SCHED_SRC) src/kernel/mm/heap.c src/kernel/mm/heap_pool.c src/kernel/mm/heap_pool.h src/include/kernel/heap.h src/include/kernel/malloc.h src/include/kernel/scheduler.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -pthread -DKERNEL_SPINLOCK_HOST_TEST -DKERNEL_WITNESS_SPIN \
		-Isrc/include -Isrc/limine tests/mm/test_heap.c src/kernel/mm/heap.c src/kernel/mm/heap_pool.c $(HEAP_SCHED_SRC) -o $@

.PHONY: user-balance-check
user-balance-check: $(BUILD_DIR)/test_user_balance
	$<

$(BUILD_DIR)/test_user_balance: tests/mm/test_user_balance.c src/kernel/proc/user_balance.h src/kernel/proc/user_priority.h src/include/kernel/timer.h src/include/kernel/scheduler.h src/include/kernel/smp.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/include -Isrc/limine $< -o $@

.PHONY: loadavg-check
loadavg-check: $(BUILD_DIR)/test_loadavg
	$<

$(BUILD_DIR)/test_loadavg: tests/mm/test_loadavg.c src/kernel/sched/loadavg.h src/include/abi/sysctl.h src/include/kernel/timer.h | $(BUILD_DIR)
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Isrc/include $< -lm -o $@

.PHONY: scheduler-check
scheduler-check: loadavg-check user-balance-check check-ovmf musl $(BUILD_DIR)/kernel-sched.elf $(BUILD_DIR)/initramfs.cpio $(BUILD_DIR)/shell.elf $(BUILD_DIR)/populate_root $(BUILD_DIR)/fsck_silliconfs
	python3 -B tests/storage/check_trim.py "$(QEMU)" "$(OVMF_CODE)" "$(BUILD_DIR)" "$@"

$(BUILD_DIR)/preempt_guest.o: tests/mm/preempt_guest.c src/include/kernel/witness.h src/include/kernel/sync.h src/include/kernel/scheduler.h src/include/kernel/smp.h src/include/kernel/timer.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel-sched.elf: $(BUILD_DIR)/kernel.elf $(BUILD_DIR)/preempt_guest.o
	$(LD) $(KERNEL_LDFLAGS) --wrap=vfs_writeback_start $(KERNEL_OBJECTS) $(USBX_KERNEL_OBJECTS) $(BUILD_DIR)/preempt_guest.o $(BUILD_DIR)/usbx/libusbx.a -o $@
