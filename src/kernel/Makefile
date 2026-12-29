# Internal file rules; included from the root build graph.

kernel: $(BUILD_DIR)/kernel.elf

CYCLONE_STACK_SOURCES := core/net.c core/net_mem.c core/net_misc.c core/nic.c \
	core/ethernet.c core/ethernet_misc.c core/ip.c core/socket.c \
	core/socket_misc.c core/raw_socket.c core/ping.c core/tcp.c core/tcp_fsm.c core/tcp_misc.c \
	core/tcp_timer.c core/udp.c ipv4/ipv4.c ipv4/ipv4_misc.c \
	ipv4/arp.c ipv4/arp_cache.c ipv4/icmp.c ipv4/ipv4_multicast.c \
	dhcp/dhcp_common.c dhcp/dhcp_client.c dhcp/dhcp_client_fsm.c \
	dhcp/dhcp_client_misc.c
CYCLONE_STACK_OBJECTS := $(addprefix $(BUILD_DIR)/cyclone/,$(CYCLONE_STACK_SOURCES:.c=.o)) \
	$(BUILD_DIR)/cyclone/common/cpu_endian.o

$(BUILD_DIR)/cyclone/fossa64/cyclone_net.o: src/kernel/net/cyclonetcp/fossa64/cyclone_net.c \
		src/include/kernel/cyclone_net.h src/include/kernel/smp.h \
		src/kernel/net/cyclonetcp/fossa64/net_config.h \
		src/kernel/net/cyclonetcp/fossa64/os_port_config.h | $(BUILD_DIR)
	mkdir -p $(@D)
	$(CC) $(CYCLONE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/cyclone/%.o: $(CYCLONE_TCP_ROOT)/%.c \
		$(CYCLONE_PORT_ROOT)/net_config.h \
		$(CYCLONE_PORT_ROOT)/os_port_config.h | $(BUILD_DIR)
	mkdir -p $(@D)
	$(CC) $(CYCLONE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/cyclone/common/cpu_endian.o: $(CYCLONE_COMMON_ROOT)/cpu_endian.c \
		$(CYCLONE_PORT_ROOT)/os_port_config.h | $(BUILD_DIR)
	mkdir -p $(@D)
	$(CC) $(CYCLONE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/cyclone-config-check.o: src/kernel/net/cyclonetcp/fossa64/config_check.c \
		src/kernel/net/cyclonetcp/fossa64/os_port_config.h \
		src/kernel/net/cyclonetcp/fossa64/net_config.h | $(BUILD_DIR)
	$(CC) $(CYCLONE_CFLAGS) -fsyntax-only $<
	$(CC) $(CYCLONE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/main.o: src/kernel/main.c src/include/kernel/pcc.h src/include/kernel/boot.h src/include/kernel/log.h \
		src/include/kernel/framebuffer.h \
		src/include/kernel/pmm.h src/include/kernel/vmm.h src/include/kernel/heap.h \
		src/include/kernel/errno.h \
		src/include/kernel/timer.h src/include/kernel/scheduler.h src/include/kernel/smp.h \
		src/include/arch/x86_64/lapic.h src/include/arch/x86_64/interrupts.h \
		src/include/arch/x86_64/user.h src/include/kernel/fd.h src/include/kernel/syscall.h \
		src/include/kernel/elf.h src/include/kernel/module.h src/include/kernel/process.h src/include/kernel/vfs.h \
		src/include/arch/x86_64/acpi.h src/include/arch/x86_64/ioapic.h \
		src/include/arch/x86_64/pci.h \
		src/include/kernel/dma.h \
		src/include/kernel/e1000.h src/include/kernel/e1000_profile.h \
		src/include/kernel/udp_socket.h \
		src/include/kernel/network_service.h \
		src/include/kernel/framebuffer_device.h src/include/abi/framebuffer.h \
	src/include/kernel/random.h src/include/kernel/boot_entropy.h \
	src/include/kernel/entropy.h \
	src/include/kernel/rdseed.h \
	src/include/kernel/virtio_rng.h \
	src/include/kernel/smp.h \
		src/include/arch/x86_64/ahci.h src/include/kernel/block.h \
		src/include/kernel/block_silliconfs.h src/include/kernel/silliconfs.h \
		src/include/kernel/devfs.h src/include/kernel/sysinfo.h \
		src/include/arch/x86_64/fpu.h \
		src/include/kernel/tty.h \
		src/include/kernel/framebuffer_device.h \
		src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/boot.o: src/kernel/core/boot/boot.c src/include/kernel/boot.h src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/boot_entropy.o: src/kernel/core/boot/boot_entropy.c \
		src/include/kernel/boot_entropy.h src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/entropy.o: src/kernel/random/entropy.c src/include/kernel/entropy.h \
		src/include/kernel/random.h src/include/kernel/rdseed.h \
		src/include/kernel/virtio_rng.h src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -DFOSSA64_KERNEL -Iinclude -c $< -o $@

$(BUILD_DIR)/rdseed.o: src/kernel/drivers/entropy/rdseed.c \
		src/include/kernel/rdseed.h src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -DFOSSA64_KERNEL -Iinclude -c $< -o $@

$(BUILD_DIR)/virtio_rng.o: src/kernel/drivers/entropy/virtio_rng.c \
		src/include/kernel/virtio_rng.h src/include/kernel/dma.h \
		src/include/arch/x86_64/pci.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -DFOSSA64_KERNEL -Iinclude -c $< -o $@

$(BUILD_DIR)/pmm.o: src/kernel/mm/pmm.c src/include/kernel/pmm.h \
		src/include/kernel/boot.h src/include/kernel/spinlock.h src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/text_pages.o: src/kernel/mm/text.c src/include/kernel/text.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/vmm.o: src/kernel/mm/vmm.c src/include/kernel/vmm.h \
		src/include/arch/x86_64/copy.h \
		src/include/kernel/pmm.h src/include/kernel/boot.h src/include/kernel/log.h \
		src/include/kernel/shm.h src/include/kernel/smp.h src/include/kernel/spinlock.h \
		src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/dma.o: src/kernel/mm/dma.c src/include/kernel/dma.h \
		src/include/kernel/pmm.h src/include/kernel/vmm.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/dma_ring.o: src/kernel/mm/dma_ring.c src/include/kernel/dma_ring.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/shm.o: src/kernel/mm/shm.c src/include/kernel/shm.h \
		src/include/kernel/vmm.h src/include/kernel/pmm.h src/include/kernel/heap.h \
		src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/heap.o: src/kernel/mm/heap.c src/include/kernel/heap.h \
		src/include/kernel/vmm.h src/include/kernel/pmm.h \
		src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/log.o: src/kernel/core/log/log.c src/include/kernel/log.h src/include/kernel/tty.h \
		src/include/kernel/framebuffer.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/fd.o: src/kernel/proc/fd.c src/include/kernel/fd.h src/include/kernel/log.h \
		src/include/kernel/heap.h src/include/kernel/vfs.h src/include/kernel/tty.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pipe.o: src/kernel/ipc/pipe.c src/include/kernel/pipe.h \
		src/include/kernel/process.h src/include/kernel/fd.h src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c src/kernel/ipc/pipe.c -o $@

$(BUILD_DIR)/pipe_buffer.o: src/kernel/ipc/pipe_buffer.c src/include/kernel/pipe.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/unix_socket.o: src/kernel/ipc/unix_socket.c \
		src/include/kernel/unix_socket.h src/include/kernel/fd.h \
		src/include/kernel/process.h src/include/kernel/heap.h \
		src/include/kernel/spinlock.h src/include/abi/unix_socket.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/terminal.o: src/kernel/tty/term/terminal.c src/include/kernel/terminal.h \
		src/include/kernel/fd.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/keyboard.o: src/kernel/tty/ctrl/keyboard.c \
		src/include/arch/x86_64/ps2_keyboard.h src/include/kernel/terminal.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

# The existing vendored PNG decoder and zlib are host-only build tools.
LOGO_SPNG := src/tools/pkg/repo/_src/twm/deps/libjpeg-turbo/src/spng
$(BUILD_DIR)/mklogo: src/tools/packers/mklogo.c $(LOGO_SPNG)/spng.c \
		$(LOGO_SPNG)/spng.h $(wildcard $(LOGO_SPNG)/zlib/*.[ch]) | $(BUILD_DIR)
	$(CC) -std=c11 -O2 -DSPNG_STATIC -I$(LOGO_SPNG) -I$(LOGO_SPNG)/zlib \
		$(filter %.c,$^) -o $@

$(BUILD_DIR)/fossa64_logo.h: other/logo.png $(BUILD_DIR)/mklogo
	@set -eu; tmp=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -f "$$tmp"' EXIT HUP INT TERM; \
	$(BUILD_DIR)/mklogo "$<" > "$$tmp"; mv -f "$$tmp" '$@'

$(BUILD_DIR)/framebuffer.o: src/kernel/tty/fb/framebuffer.c \
		src/include/kernel/framebuffer.h src/include/kernel/terminal.h \
		src/kernel/tty/font/font.h $(BUILD_DIR)/fossa64_logo.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/framebuffer_blit.o: src/kernel/tty/fb/framebuffer_blit.c \
		src/include/kernel/framebuffer_device.h src/include/abi/framebuffer.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

.PHONY: check-framebuffer
check-framebuffer: | $(BUILD_DIR)
	$(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/limine \
		src/kernel/tty/fb/test_blit.c src/kernel/tty/fb/framebuffer_blit.c -o $(BUILD_DIR)/test-blit
	$(BUILD_DIR)/test-blit

$(BUILD_DIR)/framebuffer_device.o: src/kernel/tty/fb/framebuffer_device.c \
		src/include/kernel/framebuffer_device.h src/include/abi/framebuffer.h \
		src/include/kernel/vmm.h src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/tty.o: src/kernel/tty/term/tty.c src/include/kernel/tty.h \
		src/include/kernel/terminal.h src/include/kernel/framebuffer.h \
		src/include/arch/x86_64/ps2_keyboard.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/ps2_keyboard.o: src/kernel/drivers/input/ps2/ps2_keyboard.c \
		src/include/arch/x86_64/ps2_keyboard.h src/include/kernel/terminal.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/string.o: src/kernel/core/lib/string.c | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/vfs.o: src/kernel/fs/vfs/vfs.c src/include/kernel/vfs.h \
		src/include/kernel/fd.h src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/devfs.o: src/kernel/fs/devfs/devfs.c src/include/kernel/devfs.h \
		src/include/kernel/vfs.h src/include/kernel/fd.h src/include/kernel/heap.h \
		src/include/kernel/tty.h src/include/kernel/log.h src/include/kernel/random.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/hda_probe.o: src/kernel/drivers/audio/hda_probe.c src/include/kernel/hda_probe.h src/include/arch/x86_64/pci_resource.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/sysinfo.o: src/kernel/core/sysinfo.c src/include/kernel/sysinfo.h src/include/kernel/i915.h \
		src/include/abi/sysctl.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/ramfs.o: src/kernel/fs/ramfs/ramfs.c src/include/kernel/vfs.h \
		src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/initramfs.o: src/kernel/fs/initramfs/initramfs.c src/include/kernel/vfs.h \
		src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/silliconfs.o: src/kernel/fs/silliconfs/silliconfs.c \
		src/include/kernel/silliconfs.h src/include/kernel/vfs.h \
		src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

SYSCALL_SOURCES := s_dispatch s_device s_file s_io s_memory s_net s_proc \
	s_system s_time
SYSCALL_OBJECTS := $(addprefix $(BUILD_DIR)/syscall/,$(addsuffix .o,$(SYSCALL_SOURCES)))

$(BUILD_DIR)/syscall/%.o: src/kernel/core/syscall/%.c \
		src/kernel/core/syscall/syscall_internal.h | $(BUILD_DIR)
	mkdir -p $(@D)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/elf.o: src/kernel/proc/elf.c src/include/kernel/elf.h src/include/kernel/vmm.h \
		src/include/kernel/heap.h src/include/kernel/pmm.h src/include/kernel/shm.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/module.o: src/kernel/module/module.c src/include/kernel/module.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/module_loader.o: src/kernel/module/loader.c src/include/kernel/module.h \
		src/include/kernel/vmm.h src/include/kernel/pmm.h src/include/kernel/heap.h \
		src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/process.o: src/kernel/proc/process.c src/include/kernel/process.h \
		src/include/kernel/syscall.h src/include/abi/syscall.h \
		src/include/kernel/signal_state.h src/include/kernel/elf.h src/include/kernel/vmm.h src/include/kernel/heap.h \
		src/include/kernel/pmm.h src/include/kernel/fd.h src/include/kernel/timer.h \
		src/include/kernel/smp.h \
		src/include/kernel/network_service.h \
		src/include/arch/x86_64/gdt.h src/include/arch/x86_64/fpu.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/signal_state.o: src/kernel/proc/signal_state.c \
		src/include/kernel/signal_state.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/interrupts.o: src/kernel/arch/x86_64/interrupts/interrupts.c \
		src/include/arch/x86_64/gdt.h src/include/arch/x86_64/interrupts.h \
		src/include/kernel/log.h src/include/kernel/process.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/gdt.o: src/kernel/arch/x86_64/cpu/gdt.c src/include/arch/x86_64/gdt.h \
		src/include/kernel/smp.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/smp.o: src/kernel/arch/x86_64/cpu/smp.c src/include/kernel/smp.h \
		src/include/arch/x86_64/interrupts.h src/include/arch/x86_64/lapic.h \
		src/include/kernel/spinlock.h src/include/kernel/log.h src/include/kernel/vmm.h \
		src/include/kernel/scheduler.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -Ilimine -c $< -o $@

$(BUILD_DIR)/smp_topology.o: src/kernel/arch/x86_64/cpu/smp_topology.c \
		src/include/kernel/smp.h src/limine/limine.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -Ilimine -c $< -o $@

$(BUILD_DIR)/smp_asm.o: src/kernel/arch/x86_64/cpu/smp.S src/include/abi/syscall.h src/include/abi/syscall_list.h | $(BUILD_DIR)
	$(CC) $(KERNEL_ASFLAGS) -Isrc/include -c $< -o $@

$(BUILD_DIR)/fpu.o: src/kernel/arch/x86_64/cpu/fpu.c \
		src/include/arch/x86_64/fpu.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/random.o: src/kernel/random/random.c src/include/kernel/random.h \
		src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/lapic.o: src/kernel/arch/x86_64/controllers/lapic.c \
		src/include/arch/x86_64/lapic.h src/include/kernel/vmm.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/ioapic.o: src/kernel/arch/x86_64/controllers/ioapic.c \
		src/include/arch/x86_64/ioapic.h src/include/arch/x86_64/acpi.h \
		src/include/kernel/vmm.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pci.o: src/kernel/drivers/bus/pci/pci.c \
		src/include/arch/x86_64/pci.h src/include/arch/x86_64/acpi.h \
		src/include/kernel/vmm.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pci_resource.o: src/kernel/drivers/bus/pci/pci_resource.c \
		src/include/arch/x86_64/pci_resource.h src/include/arch/x86_64/pci.h \
		src/include/kernel/vmm.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

I915_DIR := src/kernel/drivers/gpu/i915
I915_VENDOR := $(I915_DIR)/upstream
I915_INCLUDES := -I$(I915_DIR)/linuxkpi -I$(I915_VENDOR)/include \
	-I$(I915_VENDOR)/drivers/gpu/drm/i915
I915_HEADERS := $(wildcard $(I915_DIR)/linuxkpi/linux/*.h $(I915_DIR)/linuxkpi/drm/*.h $(I915_DIR)/linuxkpi/drm/display/*.h) \
	$(addprefix $(I915_VENDOR)/,$(shell cut -c67- $(I915_VENDOR)/SHA256SUMS))
I915_RECT := $(I915_VENDOR)/drivers/gpu/drm/drm_rect.c
$(BUILD_DIR)/i915_drm_rect.o: $(I915_RECT) $(I915_HEADERS) | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) $(I915_INCLUDES) -c $< -o $@

$(BUILD_DIR)/i915_%.o: $(I915_DIR)/%.c $(I915_DIR)/display.h $(I915_DIR)/scanout.h $(I915_DIR)/blt.h $(I915_DIR)/guc.h $(I915_DIR)/guc_ct.h src/include/kernel/boot.h src/include/kernel/i915.h $(I915_HEADERS) | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) $(I915_INCLUDES) -c $< -o $@

I915_CHECK_FLAGS := $(I915_INCLUDES) -DI915_TEST_MMIO -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/limine
I915_CHECK_SRC := $(addprefix $(I915_DIR)/,display.c link.c panel.c ggtt.c gt.c pci.c)
.PHONY: check-i915
check-i915: | $(BUILD_DIR)
	cd $(I915_VENDOR) && sha256sum -c SHA256SUMS
	$(CC) $(I915_CHECK_FLAGS) $(I915_DIR)/test_guc.c $(I915_DIR)/guc.c $(I915_DIR)/guc_dma.c $(I915_DIR)/guc_ads.c src/kernel/core/boot/boot.c -o $(BUILD_DIR)/test-i915-guc
	$(BUILD_DIR)/test-i915-guc
	$(CC) $(I915_CHECK_FLAGS) $(I915_DIR)/test_blt.c $(I915_DIR)/blt.c $(I915_DIR)/lrc.c -o $(BUILD_DIR)/test-i915-blt
	$(BUILD_DIR)/test-i915-blt
	$(CC) $(I915_CHECK_FLAGS) -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-DKERNEL_SPINLOCK_HOST_TEST $(I915_DIR)/test_scanout.c $(I915_DIR)/cursor.c $(I915_DIR)/blt.c $(I915_DIR)/lrc.c $(I915_DIR)/ppgtt.c $(I915_DIR)/display.c $(I915_DIR)/flip.c $(I915_DIR)/gem.c $(I915_DIR)/kms.c $(I915_DIR)/panel.c $(I915_RECT) $(I915_DIR)/scanout.c $(I915_DIR)/bind.c src/kernel/mm/shm.c \
		src/kernel/tty/fb/framebuffer_blit.c -o $(BUILD_DIR)/test-i915-scanout
	$(BUILD_DIR)/test-i915-scanout
	$(CC) $(I915_CHECK_FLAGS) $(I915_DIR)/test_aux.c $(I915_DIR)/aux.c -o $(BUILD_DIR)/test-i915-aux
	$(BUILD_DIR)/test-i915-aux
	$(CC) $(I915_CHECK_FLAGS) $(I915_DIR)/test.c $(I915_CHECK_SRC) -o $(BUILD_DIR)/test-i915
	$(BUILD_DIR)/test-i915
	$(CC) $(I915_CHECK_FLAGS) -DKERNEL_SPINLOCK_HOST_TEST -ffunction-sections -Wl,--gc-sections \
		$(I915_DIR)/test_pci.c $(I915_DIR)/wopcm.c $(I915_DIR)/guc.c $(I915_DIR)/guc_dma.c $(I915_DIR)/guc_ads.c $(I915_DIR)/guc_stage.c $(I915_DIR)/blt.c $(I915_DIR)/lrc.c $(I915_DIR)/ppgtt.c src/kernel/tty/fb/framebuffer_blit.c $(I915_RECT) $(I915_DIR)/bind.c $(I915_DIR)/scanout.c \
		$(I915_CHECK_SRC) $(I915_DIR)/irq.c $(I915_DIR)/flip.c $(I915_DIR)/frame.c $(I915_DIR)/cursor.c $(I915_DIR)/vbt.c $(I915_DIR)/aux.c $(I915_DIR)/dpcd.c $(I915_DIR)/drm_dp.c src/kernel/drivers/bus/pci/pci.c \
		src/kernel/drivers/bus/pci/pci_resource.c -o $(BUILD_DIR)/test-i915-pci
	$(BUILD_DIR)/test-i915-pci
	$(BUILD_DIR)/test-i915-pci --synthetic
	$(BUILD_DIR)/test-i915-pci --guc-pin
	$(BUILD_DIR)/test-i915-pci --guc-load
	$(BUILD_DIR)/test-i915-pci --guc-timeout
	$(BUILD_DIR)/test-i915-pci --guc-stall
	$(BUILD_DIR)/test-i915-pci --guc-auth
	$(BUILD_DIR)/test-i915-pci --guc-ct
	$(BUILD_DIR)/test-i915-pci --ct-fail
	$(BUILD_DIR)/test-i915-pci --ct-timeout
	$(BUILD_DIR)/test-i915-pci --ct-auth
	$(BUILD_DIR)/test-i915-pci --ct-retry
	$(BUILD_DIR)/test-i915-pci --ct-key
	$(BUILD_DIR)/test-i915-pci --ring-fence
	$(BUILD_DIR)/test-i915-pci --ring-short
	$(BUILD_DIR)/test-i915-pci --ring-overflow
	$(BUILD_DIR)/test-i915-pci --ring-timeout
	$(BUILD_DIR)/test-i915-pci --ring-failure
	$(BUILD_DIR)/test-i915-pci --ring-origin
	$(BUILD_DIR)/test-i915-pci --ring-retry
	$(BUILD_DIR)/test-i915-pci --ring-status
	$(BUILD_DIR)/test-i915-pci --bcs-pin
	$(BUILD_DIR)/test-i915-pci --bcs-timeout
	$(BUILD_DIR)/test-i915-pci --bcs-auth
	$(BUILD_DIR)/test-i915-pci --bcs-register
	$(BUILD_DIR)/test-i915-pci --reg-late-head
	$(BUILD_DIR)/test-i915-pci --reg-stuck-head
	$(BUILD_DIR)/test-i915-pci --reg-pending
	$(BUILD_DIR)/test-i915-pci --reg-partial-head
	$(BUILD_DIR)/test-i915-pci --reg-stall
	$(BUILD_DIR)/test-i915-pci --reg-no-event
	$(BUILD_DIR)/test-i915-pci --reg-bad-id
	$(BUILD_DIR)/test-i915-pci --reg-bad-type
	$(BUILD_DIR)/test-i915-pci --reg-bad-tail
	$(BUILD_DIR)/test-i915-pci --reg-auth
	$(BUILD_DIR)/test-i915-pci --reg-ct-timeout
	$(BUILD_DIR)/test-i915-pci --bcs-copy
	$(BUILD_DIR)/test-i915-pci --copy-timeout
	$(BUILD_DIR)/test-i915-pci --copy-corrupt
	$(BUILD_DIR)/test-i915-pci --copy-seqno
	$(BUILD_DIR)/test-i915-pci --copy-enable
	$(BUILD_DIR)/test-i915-pci --copy-disable
	$(BUILD_DIR)/test-i915-pci --copy-stale
	$(BUILD_DIR)/test-i915-pci --copy-auth
	$(BUILD_DIR)/test-i915-pci --bcs-damage
	$(BUILD_DIR)/test-i915-pci --damage-timeout
	$(BUILD_DIR)/test-i915-pci --damage-outside
	$(BUILD_DIR)/test-i915-pci --damage-overlap
	$(BUILD_DIR)/test-i915-pci --damage-seqno
	$(BUILD_DIR)/test-i915-pci --damage-tail
	$(BUILD_DIR)/test-i915-pci --damage-stall
	$(BUILD_DIR)/test-i915-pci --bcs-present
	$(BUILD_DIR)/test-i915-pci --bcs-msi
	$(BUILD_DIR)/test-i915-pci --frame-auth-loss
	$(BUILD_DIR)/test-i915-pci --frame-stall
	$(BUILD_DIR)/test-i915-pci --frame-reset
	$(BUILD_DIR)/test-i915-pci --frame-short
	$(BUILD_DIR)/test-i915-pci --frame-close-timeout
	$(BUILD_DIR)/test-i915-pci --flip
	$(BUILD_DIR)/test-i915-pci --irq-timeout
	$(BUILD_DIR)/test-i915-pci --irq-loss

$(BUILD_DIR)/nouveau_device.o: src/kernel/drivers/gpu/nouveau/device.c \
		src/include/kernel/nouveau.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_pci.o: src/kernel/drivers/gpu/nouveau/pci.c \
		src/include/kernel/nouveau.h src/include/arch/x86_64/pci_resource.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_bios.o: src/kernel/drivers/gpu/nouveau/bios.c \
		src/include/kernel/nouveau_bios.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_bios_shadow.o: src/kernel/drivers/gpu/nouveau/bios_shadow.c \
		src/include/kernel/nouveau_bios.h src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_edid.o: src/kernel/drivers/gpu/nouveau/edid.c \
		src/include/kernel/nouveau_edid.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_ddc.o: src/kernel/drivers/gpu/nouveau/ddc.c \
		src/include/kernel/nouveau_edid.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_ddc_pci.o: src/kernel/drivers/gpu/nouveau/ddc_pci.c \
		src/include/kernel/nouveau_edid.h src/include/kernel/timer.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_display.o: src/kernel/drivers/gpu/nouveau/display.c \
		src/include/kernel/nouveau_display.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_display_pci.o: src/kernel/drivers/gpu/nouveau/display_pci.c \
		src/include/kernel/nouveau_display.h src/include/kernel/nouveau_engine.h src/include/kernel/nouveau_memory.h src/include/kernel/nouveau_vram.h src/include/kernel/framebuffer_device.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_memory.o: src/kernel/drivers/gpu/nouveau/memory.c \
		src/include/kernel/nouveau_memory.h src/include/kernel/nouveau_display.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_memory_dma.o: src/kernel/drivers/gpu/nouveau/memory_dma.c \
		src/include/kernel/nouveau_memory.h src/include/kernel/dma.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_vram.o: src/kernel/drivers/gpu/nouveau/vram.c \
		src/include/kernel/nouveau_vram.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_vram_pci.o: src/kernel/drivers/gpu/nouveau/vram_pci.c \
		src/include/kernel/nouveau_vram.h src/include/kernel/heap.h src/include/kernel/framebuffer_device.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_vram_pool.o: src/kernel/drivers/gpu/nouveau/vram_pool.c \
		src/include/kernel/nouveau_vram_pool.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_channel.o: src/kernel/drivers/gpu/nouveau/channel.c \
		src/include/kernel/nouveau_channel.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_channel_pci.o: src/kernel/drivers/gpu/nouveau/channel_pci.c \
		src/include/kernel/nouveau_channel.h src/include/kernel/nouveau_engine.h src/include/kernel/dma.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_upload.o: src/kernel/drivers/gpu/nouveau/upload.c \
		src/include/kernel/nouveau_upload.h src/include/kernel/nouveau_vram_pool.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_engine.o: src/kernel/drivers/gpu/nouveau/engine.c \
		src/include/kernel/nouveau_engine.h src/include/kernel/nouveau_upload.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_engine_pci.o: src/kernel/drivers/gpu/nouveau/engine_pci.c \
		src/include/kernel/nouveau_engine.h src/include/kernel/timer.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_upload_pci.o: src/kernel/drivers/gpu/nouveau/upload_pci.c \
		src/include/kernel/nouveau_engine.h src/include/kernel/nouveau_channel.h src/include/kernel/nouveau_memory.h src/include/kernel/heap.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_supervisor.o: src/kernel/drivers/gpu/nouveau/supervisor.c \
		src/include/kernel/nouveau_supervisor.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/nouveau_pll.o: src/kernel/drivers/gpu/nouveau/pll.c \
		src/include/kernel/nouveau_pll.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

.PHONY: check-nouveau
check-nouveau:
	python3 src/tools/checks/nouveau.py

$(BUILD_DIR)/netbuf.o: src/kernel/net/core/netbuf.c src/include/kernel/netbuf.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pcc_native.o: src/kernel/module/pcc_native.c src/include/kernel/pcc_native.h \
		src/include/kernel/pcc_program.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pcc_program.o: src/kernel/core/pcc/program.c src/include/kernel/pcc_program.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pcc_notes.o: src/kernel/core/pcc/notes.c src/include/kernel/pcc_syscall.h \
		src/include/abi/pcc.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/pcc_syscalls.o: src/kernel/core/pcc/syscalls.c src/include/kernel/pcc_syscall.h \
		src/include/kernel/pcc_program.h src/include/abi/syscall_list.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/pcc.o: src/kernel/net/core/pcc.c src/include/kernel/pcc.h \
		src/include/kernel/pcc_program.h src/include/kernel/pcc_native.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/netdev.o: src/kernel/net/core/netdev.c src/include/kernel/pcc.h src/include/kernel/netdev.h \
		src/include/kernel/netbuf.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/udp_socket.o: src/kernel/net/udp/udp_socket.c \
		src/include/kernel/udp_socket.h \
		src/include/kernel/cyclone_net.h \
		src/include/kernel/netdev.h src/include/kernel/netbuf.h \
		src/include/kernel/fd.h src/include/kernel/timer.h src/include/kernel/errno.h \
		src/include/kernel/icmp_echo.h src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/tcp_socket.o: src/kernel/net/tcp/tcp_socket.c \
		src/include/kernel/tcp_socket.h src/include/kernel/cyclone_net.h \
		src/include/kernel/errno.h src/include/kernel/fd.h src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/network_service.o: src/kernel/net/service/network_service.c \
		src/include/kernel/network_service.h src/include/kernel/udp_socket.h \
		src/include/kernel/errno.h src/include/kernel/spinlock.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/e1000_profile.o: src/kernel/drivers/net/e1000/e1000_profile.c \
		src/include/kernel/e1000_profile.h src/include/arch/x86_64/pci.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/e1000_ring.o: src/kernel/drivers/net/e1000/e1000_ring.c \
		src/include/kernel/e1000_ring.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/e1000.o: src/kernel/drivers/net/e1000/e1000.c src/include/kernel/e1000.h \
		src/include/kernel/e1000_profile.h src/include/arch/x86_64/pci_resource.h \
		src/include/kernel/e1000_ring.h src/include/kernel/dma.h \
		src/include/kernel/dma_ring.h src/include/kernel/netdev.h \
		src/include/kernel/netbuf.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/e1000_reset.o: src/kernel/drivers/net/e1000/e1000_reset.c src/include/kernel/e1000.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/nvme.o: src/kernel/drivers/storage/nvme.c src/include/arch/x86_64/nvme.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/ahci.o: src/kernel/drivers/storage/ahci.c \
		src/include/arch/x86_64/ahci.h src/include/arch/x86_64/pci.h \
		src/include/kernel/block.h src/include/kernel/errno.h src/include/kernel/dma.h src/include/kernel/pmm.h \
		src/include/kernel/vmm.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/block.o: src/kernel/fs/block/block.c src/include/kernel/block.h \
		src/include/kernel/errno.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/mount.o: src/kernel/fs/block/mount.c src/include/kernel/mount.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/root_device.o: src/kernel/fs/block/root_device.c src/include/kernel/root_device.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/gpt.o: src/kernel/fs/block/gpt.c src/include/kernel/gpt.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/block_silliconfs.o: src/kernel/fs/block/block_silliconfs.c \
		src/include/kernel/block_silliconfs.h src/include/kernel/block.h \
		src/include/kernel/errno.h src/include/kernel/silliconfs.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/acpi.o: src/kernel/arch/x86_64/firmware/acpi.c \
		src/include/arch/x86_64/acpi.h src/include/kernel/heap.h \
		src/include/kernel/log.h src/include/kernel/timer.h src/include/kernel/vmm.h \
		src/kernel/arch/x86_64/firmware/acpica/source/include/acpi.h \
		src/kernel/arch/x86_64/firmware/acpica/source/include/acpiosxf.h \
		src/kernel/arch/x86_64/firmware/acpica/source/include/acpixf.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -DFOSSA64_KERNEL \
		-isystem src/kernel/arch/x86_64/firmware/acpica/source/include -Iinclude -c $< -o $@

$(BUILD_DIR)/timer.o: src/kernel/arch/x86_64/timer/timer.c \
		src/include/arch/x86_64/lapic.h src/include/arch/x86_64/interrupts.h \
		src/include/kernel/timer.h src/include/kernel/process.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/scheduler.o: src/kernel/sched/scheduler.c \
		src/include/kernel/scheduler.h src/include/kernel/heap.h src/include/kernel/vmm.h \
		src/include/kernel/smp.h src/include/kernel/spinlock.h \
		src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/gdt_asm.o: src/kernel/arch/x86_64/cpu/gdt.S | $(BUILD_DIR)
	$(CC) $(KERNEL_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/interrupts_asm.o: src/kernel/arch/x86_64/interrupts/interrupts.S | $(BUILD_DIR)
	$(CC) $(KERNEL_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/context.o: src/kernel/arch/x86_64/context/context.S | $(BUILD_DIR)
	$(CC) $(KERNEL_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/user_entry.o: src/kernel/arch/x86_64/context/user_entry.S | $(BUILD_DIR)
	$(CC) $(KERNEL_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/user_entry_c.o: src/kernel/arch/x86_64/context/user_entry.c \
		src/include/arch/x86_64/user.h src/include/kernel/smp.h src/include/kernel/log.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/acpica/%.o: $(ACPICA_ROOT)/%.c \
		$(ACPICA_ROOT)/include/platform/acenv.h \
		$(ACPICA_ROOT)/include/platform/acfossa64.h \
		$(ACPICA_ROOT)/include/ctype.h
	mkdir -p $(dir $@)
	$(CC) $(ACPICA_CFLAGS) -c $< -o $@

$(BUILD_DIR)/reset.o: src/kernel/arch/x86_64/cpu/reset.c \
		src/include/arch/x86_64/reset.h src/include/arch/x86_64/acpi.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

KERNEL_OBJECTS := $(BUILD_DIR)/main.o $(BUILD_DIR)/boot.o $(BUILD_DIR)/boot_entropy.o $(BUILD_DIR)/entropy.o $(BUILD_DIR)/random.o $(BUILD_DIR)/rdseed.o $(BUILD_DIR)/pmm.o \
	$(BUILD_DIR)/virtio_rng.o \
	$(BUILD_DIR)/vmm.o $(BUILD_DIR)/text_pages.o $(BUILD_DIR)/shm.o $(BUILD_DIR)/heap.o $(BUILD_DIR)/log.o \
	$(BUILD_DIR)/gdt.o $(BUILD_DIR)/smp.o $(BUILD_DIR)/smp_topology.o \
	$(BUILD_DIR)/smp_asm.o \
	$(BUILD_DIR)/fpu.o $(BUILD_DIR)/lapic.o $(BUILD_DIR)/acpi.o \
	$(BUILD_DIR)/ioapic.o $(BUILD_DIR)/reset.o $(BUILD_DIR)/ahci.o $(BUILD_DIR)/nvme.o $(BUILD_DIR)/block.o \
	$(BUILD_DIR)/block_silliconfs.o $(BUILD_DIR)/gpt.o $(BUILD_DIR)/root_device.o $(BUILD_DIR)/mount.o \
	$(BUILD_DIR)/pci.o $(BUILD_DIR)/pci_resource.o $(BUILD_DIR)/dma.o \
	$(BUILD_DIR)/i915_wopcm.o $(BUILD_DIR)/i915_guc_stage.o $(BUILD_DIR)/i915_guc_ads.o $(BUILD_DIR)/i915_guc_dma.o $(BUILD_DIR)/i915_guc.o $(BUILD_DIR)/i915_lrc.o $(BUILD_DIR)/i915_ppgtt.o $(BUILD_DIR)/i915_blt.o $(BUILD_DIR)/i915_gt.o $(BUILD_DIR)/i915_kms.o $(BUILD_DIR)/i915_gem.o $(BUILD_DIR)/i915_drm_rect.o $(BUILD_DIR)/i915_drm_dp.o $(BUILD_DIR)/i915_dpcd.o $(BUILD_DIR)/i915_aux.o $(BUILD_DIR)/i915_display.o $(BUILD_DIR)/i915_vbt.o $(BUILD_DIR)/i915_frame.o $(BUILD_DIR)/i915_cursor.o $(BUILD_DIR)/i915_link.o $(BUILD_DIR)/i915_panel.o $(BUILD_DIR)/i915_ggtt.o $(BUILD_DIR)/i915_scanout.o $(BUILD_DIR)/i915_irq.o $(BUILD_DIR)/i915_flip.o $(BUILD_DIR)/i915_bind.o $(BUILD_DIR)/i915_pci.o \
	$(BUILD_DIR)/nouveau_device.o $(BUILD_DIR)/nouveau_pci.o \
	$(BUILD_DIR)/nouveau_bios.o $(BUILD_DIR)/nouveau_bios_shadow.o \
	$(BUILD_DIR)/nouveau_edid.o $(BUILD_DIR)/nouveau_ddc.o $(BUILD_DIR)/nouveau_ddc_pci.o \
	$(BUILD_DIR)/nouveau_display.o $(BUILD_DIR)/nouveau_display_pci.o \
	$(BUILD_DIR)/nouveau_memory.o $(BUILD_DIR)/nouveau_memory_dma.o \
	$(BUILD_DIR)/nouveau_vram.o $(BUILD_DIR)/nouveau_vram_pci.o $(BUILD_DIR)/nouveau_vram_pool.o $(BUILD_DIR)/nouveau_channel.o $(BUILD_DIR)/nouveau_channel_pci.o $(BUILD_DIR)/nouveau_upload.o $(BUILD_DIR)/nouveau_engine.o $(BUILD_DIR)/nouveau_engine_pci.o $(BUILD_DIR)/nouveau_upload_pci.o $(BUILD_DIR)/nouveau_supervisor.o $(BUILD_DIR)/nouveau_pll.o \
	$(BUILD_DIR)/dma_ring.o $(BUILD_DIR)/netbuf.o $(BUILD_DIR)/netdev.o \
	$(BUILD_DIR)/pcc_program.o $(BUILD_DIR)/pcc_syscalls.o $(BUILD_DIR)/pcc_notes.o $(BUILD_DIR)/pcc.o \
	$(BUILD_DIR)/udp_socket.o $(BUILD_DIR)/tcp_socket.o \
	$(BUILD_DIR)/network_service.o \
	$(BUILD_DIR)/cyclone/fossa64/cyclone_net.o $(CYCLONE_STACK_OBJECTS) \
	$(BUILD_DIR)/timer.o \
	$(BUILD_DIR)/scheduler.o $(BUILD_DIR)/interrupts.o $(BUILD_DIR)/gdt_asm.o \
	$(BUILD_DIR)/interrupts_asm.o $(BUILD_DIR)/context.o $(BUILD_DIR)/fd.o \
	$(BUILD_DIR)/terminal.o $(BUILD_DIR)/keyboard.o \
	$(BUILD_DIR)/framebuffer.o $(BUILD_DIR)/framebuffer_blit.o $(BUILD_DIR)/framebuffer_device.o $(BUILD_DIR)/tty.o \
	$(BUILD_DIR)/ps2_keyboard.o \
	$(SYSCALL_OBJECTS) $(BUILD_DIR)/pipe.o $(BUILD_DIR)/pipe_buffer.o \
	$(BUILD_DIR)/unix_socket.o \
	$(BUILD_DIR)/pty.o \
	$(BUILD_DIR)/user_entry.o \
	$(BUILD_DIR)/user_entry_c.o \
	$(BUILD_DIR)/elf.o \
	$(BUILD_DIR)/module.o \
	$(BUILD_DIR)/module_loader.o $(BUILD_DIR)/pcc_native.o $(BUILD_DIR)/driver_api.o \
	$(BUILD_DIR)/process.o \
	$(BUILD_DIR)/signal_state.o \
	$(BUILD_DIR)/string.o $(BUILD_DIR)/vfs.o $(BUILD_DIR)/ramfs.o \
	$(BUILD_DIR)/initramfs.o $(BUILD_DIR)/silliconfs.o \
	$(BUILD_DIR)/devfs.o $(BUILD_DIR)/sysinfo.o $(BUILD_DIR)/hda_probe.o \
	$(ACPICA_OBJECTS)

-include $(KERNEL_OBJECTS:.o=.d)

$(BUILD_DIR)/kernel.elf: $(KERNEL_OBJECTS) $(USBX_KERNEL_OBJECTS) \
		$(BUILD_DIR)/usbx/libusbx.a src/kernel/arch/x86_64/boot/linker.ld
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_OBJECTS) $(USBX_KERNEL_OBJECTS) \
		$(BUILD_DIR)/usbx/libusbx.a -o $@

$(BUILD_DIR)/kernel-boot.elf: $(BUILD_DIR)/kernel.elf
	@set -eu; image=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -f "$$image"' EXIT HUP INT TERM; \
	$(OBJCOPY) --strip-debug '$<' "$$image"; \
	chmod 644 "$$image"; mv -f "$$image" '$@'

iso: $(BUILD_DIR)/fossa64.iso

INITRAMFS_INPUTS := $(shell find src/initramfs -print)

$(BUILD_DIR)/initramfs.cpio: src/tools/packers/mkinitramfs.py $(INITRAMFS_INPUTS) | $(BUILD_DIR)
	python3 src/tools/packers/mkinitramfs.py src/initramfs $@

live-iso: $(BUILD_DIR)/fossa64-live.iso

PCC_SOURCE ?= src/kernel/net/core/ethernet.filter
PCC_CONTRACT ?= ipv4-arp
ifeq ($(PCC_CONTRACT),ipv4-arp)
PCC_PROOF_FLAG := --ipv4-arp
PCC_BOOT_FLAG := pcc_ipv4_arp
else ifeq ($(PCC_CONTRACT),basic)
PCC_PROOF_FLAG :=
PCC_BOOT_FLAG :=
else
PCC_PROOF_FLAG = $(error PCC_CONTRACT must be ipv4-arp or basic)
endif
.PHONY: pcc-checker pcc-iso pcc-filter pcc-native-iso pcc-native-filter pcc-disk-iso pcc-native-disk-iso
pcc-checker: $(BUILD_DIR)/pcc-check
PCC_CHECK_INPUTS := src/tools/pcc_check.c src/kernel/module/pcc_native.c \
		src/kernel/core/pcc/program.c src/kernel/core/pcc/syscalls.c \
		src/kernel/core/pcc/notes.c src/kernel/proc/elf.c src/include/kernel/elf.h \
		src/include/kernel/pcc_native.h src/include/kernel/pcc_program.h \
		src/include/kernel/pcc_syscall.h src/include/abi/pcc.h \
		src/include/abi/syscall.h src/include/abi/syscall_list.h
PCC_CHECK_FLAGS := -Isrc/limine -DKERNEL_SPINLOCK_HOST_TEST \
		-ffunction-sections -fdata-sections -Wl,--gc-sections
$(BUILD_DIR)/pcc-check: $(PCC_CHECK_INPUTS) | $(BUILD_DIR)
	$(CC) $(PCC_TEST_CFLAGS) $(PCC_CHECK_FLAGS) $(filter %.c,$^) -o $@

pcc-iso: $(BUILD_DIR)/fossa64-pcc.iso
pcc-native-iso: $(BUILD_DIR)/fossa64-pcc-native.iso
pcc-disk-iso: $(BUILD_DIR)/fossa64-pcc-disk.iso
pcc-native-disk-iso: $(BUILD_DIR)/fossa64-pcc-native-disk.iso

# Only replace the last usable artifact after the kernel checker accepts
# the assembler's output. Parameters are mode, contract flag, source, output.
define assemble_checked_policy
	@set -eu; tmp=$$(mktemp "$(4).tmp.XXXXXX"); \
	trap 'rm -f "$$tmp"' EXIT HUP INT TERM; \
	python3 src/tools/packers/pcc.py $(filter-out --rx,$(1)) $(2) "$(3)" "$$tmp"; \
	$(BUILD_DIR)/pcc-check $(1) $(2) "$$tmp"; \
	chmod 644 "$$tmp"; mv -f "$$tmp" "$(4)"
endef

# Reassemble even when switching to an older source with PCC_SOURCE=.
pcc-filter pcc-native-filter: $(PCC_SOURCE) src/tools/packers/pcc.py $(BUILD_DIR)/pcc-check
pcc-filter:
	$(call assemble_checked_policy,--rx,$(PCC_PROOF_FLAG),$(PCC_SOURCE),$(BUILD_DIR)/rx.pcc)

pcc-native-filter:
	$(call assemble_checked_policy,--native,$(PCC_PROOF_FLAG),$(PCC_SOURCE),$(BUILD_DIR)/rx.pcc.ko)

PCC_VM_IMAGES := $(BUILD_DIR)/fossa64-pcc.iso $(BUILD_DIR)/fossa64-pcc-disk.iso
PCC_NATIVE_IMAGES := $(BUILD_DIR)/fossa64-pcc-native.iso $(BUILD_DIR)/fossa64-pcc-native-disk.iso
PCC_IMAGES := $(PCC_VM_IMAGES) $(PCC_NATIVE_IMAGES)
LIVE_IMAGES := $(BUILD_DIR)/fossa64-live.iso $(filter-out %-disk.iso,$(PCC_IMAGES))
$(PCC_VM_IMAGES): private PCC_FILE := rx.pcc
$(PCC_VM_IMAGES): private PCC_MODE := required
$(PCC_VM_IMAGES): pcc-filter
$(PCC_NATIVE_IMAGES): private PCC_FILE := rx.pcc.ko
$(PCC_NATIVE_IMAGES): private PCC_MODE := native
$(PCC_NATIVE_IMAGES): private PCC_OPTIONS := pcc_seal
$(PCC_NATIVE_IMAGES): pcc-native-filter
$(LIVE_IMAGES): $(LIVE_ROOT_IMAGE)
$(BUILD_DIR)/fossa64.iso $(BUILD_DIR)/fossa64-live.iso $(PCC_IMAGES): \
		$(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio \
		src/limine/BOOTX64.EFI src/limine/limine-uefi-cd.bin src/kernel/Makefile
	@set -eu; tree=$$(mktemp -d '$(ISO_ROOT).XXXXXX'); \
	image=$$(mktemp '$@.tmp.XXXXXX'); \
	trap 'rm -rf "$$tree"; rm -f "$$image"' EXIT HUP INT TERM; \
	mkdir -p "$$tree/EFI/BOOT" "$$tree/boot" "$$tree/limine"; \
	cp src/limine/BOOTX64.EFI "$$tree/EFI/BOOT/BOOTX64.EFI"; \
	cp src/limine/limine-uefi-cd.bin "$$tree/limine/limine-uefi-cd.bin"; \
	cp $(BUILD_DIR)/kernel.elf "$$tree/boot/kernel.elf"; \
	cp $(BUILD_DIR)/initramfs.cpio "$$tree/boot/initramfs.cpio"; \
	entry() { \
		printf '/ %s\n    protocol: limine\n    path: boot():/boot/kernel.elf\n    module_path: boot():/boot/initramfs.cpio\n    module_string: initramfs\n    resolution: %s\n' "$$1" "$${3:-1920x1080x32}"; \
		if [ -n '$(filter $(LIVE_IMAGES),$@)' ]; then \
			printf '    module_path: boot():/boot/root.img\n    module_string: live-root\n'; \
		fi; \
		if [ -n "$$2" ]; then printf '    cmdline: %s\n' "$$2"; fi; \
	}; \
	if [ -n '$(filter $(LIVE_IMAGES),$@)' ]; then \
		cp '$(LIVE_ROOT_IMAGE)' "$$tree/boot/root.img"; \
	fi; \
	if [ -n '$(filter $(PCC_IMAGES),$@)' ]; then \
		cp '$(BUILD_DIR)/$(PCC_FILE)' "$$tree/boot/$(PCC_FILE)"; \
		{ printf 'timeout: 0\n'; entry 'Fossa64$(if $(filter $(LIVE_IMAGES),$@), Live) (PCC $(PCC_MODE))' '$(strip pcc=$(PCC_MODE) $(PCC_OPTIONS) $(PCC_BOOT_FLAG))'; \
		  printf '    module_path: boot():/boot/$(PCC_FILE)\n    module_string: net/pcc\n'; } > "$$tree/limine.conf"; \
	elif [ '$(@F)' = fossa64-live.iso ]; then \
		{ printf 'timeout: 10\n'; entry 'Fossa64 Live' '$(if $(IWL_FW_FILES),iwl-wlan)'; \
		  if [ -n '$(IWL_FW_FILES)' ]; then \
		      entry 'Fossa64 Live (without Wi-Fi)' ''; \
		      entry 'Fossa64 Live (Intel Wi-Fi firmware test)' iwl-selfload; \
		      entry 'Fossa64 Live (Intel AX201 passive scan)' iwl-scan; \
		  fi; \
		  entry 'Fossa64 Dual Boot (prepared partitions)' installer-dual; \
		  entry 'Fossa64 Installer (erase whole disk)' installer; } > "$$tree/limine.conf"; \
	else \
		{ printf 'timeout: 10\n'; entry Fossa64 ''; } > "$$tree/limine.conf"; \
	fi; \
	$(XORRISO) -as mkisofs -R -r -J \
		--efi-boot limine/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		"$$tree" -o "$$image"; \
	chmod 644 "$$image"; \
	mv -f "$$image" '$@'

$(BUILD_DIR)/pty.o: src/kernel/tty/term/pty.c src/include/kernel/pty.h src/include/kernel/pipe.h \
		src/include/kernel/fd.h
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(BUILD_DIR)/driver_api.o: src/kernel/module/driver_api.c \
		src/include/kernel/cyclone_net.h \
		src/include/kernel/udp_socket.h src/include/kernel/tcp_socket.h \
		src/include/kernel/network_service.h | $(BUILD_DIR)
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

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
	python3 -B src/tools/packers/test_pcc.py
	python3 -B src/tools/packers/test_pcc_check.py $(BUILD_DIR)/pcc-check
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
	python3 -B src/tools/packers/test_pcc_native.py $(BUILD_DIR)/test-pcc-native

.PHONY: check-pcc-boot check-pcc-native-boot
check-pcc-boot: check-ovmf pcc-iso
	python3 src/tools/check_pcc.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc.iso $(BUILD_DIR)/rx.pcc

check-pcc-native-boot: check-ovmf pcc-native-iso
	python3 src/tools/check_pcc.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-native.iso $(BUILD_DIR)/rx.pcc.ko

.PHONY: check-pcc-net check-pcc-native-net check-pcc-disk
check-pcc-net check-pcc-native-net check-pcc-disk: override PCC_SOURCE := src/kernel/net/core/ethernet.filter
check-pcc-disk: check-ovmf pcc-disk-iso pcc-native-disk-iso $(LIVE_ROOT_IMAGE)
	python3 -B src/tools/check_pcc_disk.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-disk.iso $(BUILD_DIR)/fossa64-pcc-native-disk.iso \
		$(LIVE_ROOT_IMAGE) $(PCC_CONTRACT)

check-pcc-net: check-ovmf pcc-iso
	python3 src/tools/check_pcc_net.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc.iso vm $(PCC_CONTRACT)

check-pcc-native-net: check-ovmf pcc-native-iso
	python3 src/tools/check_pcc_net.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/fossa64-pcc-native.iso x86_64 $(PCC_CONTRACT)

$(BUILD_DIR)/pcc-seal-probe.elf: src/tools/pcc_seal_probe.c
$(BUILD_DIR)/pcc-service-probe.elf: src/tools/pcc_service_probe.c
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
	python3 -B src/tools/check_pcc_init.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" "$(CC)"

check-pcc-seal: $(BUILD_DIR)/pcc-seal-probe.elf
	python3 -B src/tools/check_pcc_seal.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/pcc-seal-probe.elf

check-pcc-services: $(BUILD_DIR)/pcc-service-probe.elf $(BUILD_DIR)/init.elf \
		$(BUILD_DIR)/coreutils/svctl.elf $(BUILD_DIR)/coreutils/cat.elf \
		$(BUILD_DIR)/coreutils/pcccat.elf $(BUILD_DIR)/pcc/localipc.psc
	python3 -B src/tools/check_pcc_services.py "$(QEMU)" "$(QEMU_CPU)" "$(OVMF_CODE)" \
		$(BUILD_DIR)/pcc-service-probe.elf

# These objects share KERNEL_CFLAGS, including the debug path mapping.
$(KERNEL_OBJECTS) $(USBX_KERNEL_OBJECTS) $(USBX_OBJECTS): src/mk/common.mk
