OBJCOPY ?= objcopy
SHELL := /bin/sh

CC := gcc
HOST_CC ?= cc
LD := ld
XORRISO ?= xorriso
QEMU ?= qemu-system-x86_64
# distributions install x86_64 UEFI firmware under different names
OVMF_CODE ?= $(firstword $(wildcard \
	/usr/share/OVMF/OVMF_CODE.fd \
	/usr/share/OVMF/OVMF_CODE_4M.fd \
	/usr/share/edk2/ovmf/OVMF_CODE.fd \
	/usr/share/edk2/x64/OVMF_CODE.fd \
	/usr/share/edk2/x64/OVMF_CODE.4m.fd \
	/usr/share/qemu/edk2-x86_64-code.fd))
BUILD_DIR := src/build
ISO_ROOT := $(BUILD_DIR)/iso_root
LIBC_BUILD_DIR := src/build/musl/sysroot/lib
LIBC_ARCHIVE := $(LIBC_BUILD_DIR)/libc.a

LIBC_CFLAGS := -D_GNU_SOURCE= -std=c11 -O2 -ffreestanding -fno-builtin -fno-stack-protector \
	-fPIC -m64 -mno-red-zone \
	-Wall -Wextra -Werror -nostdinc -Isrc/include -isystem src/build/musl/sysroot/include -Isrc/user/thirdparty/musl/fossa64/overlay \
	-isystem $(shell $(CC) -print-file-name=include)

KERNEL_CFLAGS := -DKERNEL_WITNESS_SPIN -std=c11 -O2 -g -ffile-prefix-map=$(CURDIR)=. -ffreestanding -fno-stack-protector \
	-fno-pic -fno-pie -m64 -mno-red-zone -mcmodel=kernel \
	-mgeneral-regs-only \
	-Wall -Wextra -Werror -MMD -MP -Isrc/limine -Isrc/include \
	-Isrc/kernel/net/cyclonetcp/fossa64 \
	-Isrc/kernel/net/cyclonetcp -Isrc/kernel/net/cyclonetcp/common
KERNEL_LDFLAGS := -nostdlib -static -no-pie -z max-page-size=0x1000 \
	-T src/kernel/arch/x86_64/boot/linker.ld
KERNEL_ASFLAGS := -m64 -mno-red-zone
USER_C_LDFLAGS := -nostdlib -static -no-pie -T src/user/c_linker.ld

COREUTILS := ls ln mv readlink fallocate defrag fstrim cat echo pwd true false clear uname head tail wc seq mkdir rm \
	touch stat basename dirname kill nice renice sleep which ps top uptime vmstat iostat ping poweroff \
	reboot host ifconfig iw kldstat kldload kldunload pkg sysupgrade \
	pciconf netconf usbconf cpuconf blkconf newfs_silliconfs fsck_silliconfs gpart \
	installboot mount umount sync doas pccrun pcccat pcc-check lockstat
COREUTILS_ELFS := $(addprefix $(BUILD_DIR)/coreutils/,$(addsuffix .elf,$(COREUTILS)))
# keep the host image builder's destination order identical to the ELF inputs
ROOT_UTILITY_FLAGS := -DROOT_UTILITY_NAMES='$(foreach name,$(COREUTILS),"$(name)",)'

ACPICA_ROOT := src/kernel/arch/x86_64/firmware/acpica/source
CYCLONE_TCP_ROOT := src/kernel/net/cyclonetcp
CYCLONE_COMMON_ROOT := src/kernel/net/cyclonetcp/common
CYCLONE_PORT_ROOT := src/kernel/net/cyclonetcp/fossa64
CYCLONE_CFLAGS := $(KERNEL_CFLAGS) -I$(CYCLONE_PORT_ROOT) \
	-I$(CYCLONE_TCP_ROOT) -I$(CYCLONE_COMMON_ROOT) \
	-Wno-unused-parameter
ACPICA_COMPONENTS := dispatcher events executer hardware namespace parser \
	resources tables utilities
ACPICA_DIRS := $(foreach component,$(ACPICA_COMPONENTS), \
	$(ACPICA_ROOT)/components/$(component))
ACPICA_SOURCES := $(foreach directory,$(ACPICA_DIRS), \
	$(wildcard $(directory)/*.c))
ACPICA_SOURCES := $(filter-out $(ACPICA_ROOT)/components/resources/rsdump.c, \
	$(ACPICA_SOURCES))
ACPICA_OBJECTS := $(patsubst $(ACPICA_ROOT)/%.c, \
	$(BUILD_DIR)/acpica/%.o,$(ACPICA_SOURCES))
ACPICA_CFLAGS := $(KERNEL_CFLAGS) -Wno-unused-parameter -fno-builtin \
	-DBUILDING_ACPICA -DFOSSA64_KERNEL \
	-I$(ACPICA_ROOT)/include -I$(ACPICA_ROOT)/include/platform

$(BUILD_DIR):
	mkdir -p $@

# shared variables are exported for nested make invocations and tool scripts
export CC LD XORRISO QEMU OVMF_CODE BUILD_DIR ISO_ROOT
export LIBC_BUILD_DIR LIBC_ARCHIVE LIBC_CFLAGS
export KERNEL_CFLAGS KERNEL_LDFLAGS KERNEL_ASFLAGS
export USER_C_LDFLAGS COREUTILS COREUTILS_ELFS
export ACPICA_ROOT ACPICA_COMPONENTS ACPICA_DIRS ACPICA_SOURCES ACPICA_OBJECTS ACPICA_CFLAGS
export CYCLONE_TCP_ROOT CYCLONE_COMMON_ROOT CYCLONE_PORT_ROOT CYCLONE_CFLAGS
