# ET_REL modules use the kernel code model and the explicitly exported API
MODULE_CFLAGS := $(KERNEL_CFLAGS) -g0 -fno-asynchronous-unwind-tables -fno-unwind-tables
MODULE_OBJECTS := $(addprefix $(BUILD_DIR)/modules/,e1000.ko i219probe.ko i219.ko iwlprobe.ko)

modules: $(MODULE_OBJECTS)

$(BUILD_DIR)/modules/%.ko: src/kernel/module/examples/%.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -c $< -o $@
	$(OBJCOPY) --remove-section=.note.gnu.property $@

E1000_MODULE_OBJECTS := $(addprefix $(BUILD_DIR)/modules/,e1000.o e1000_profile.o e1000_ring.o e1000_reset.o e1000_entry.o)

$(BUILD_DIR)/modules/e1000_entry.o: src/kernel/drivers/net/e1000/module.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/modules/%.o: src/kernel/drivers/net/e1000/%.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/modules/e1000.ko: $(E1000_MODULE_OBJECTS) src/kernel/module/Makefile
	$(LD) -r $(E1000_MODULE_OBJECTS) -o $@
	$(OBJCOPY) --remove-section=.note.gnu.property $@

$(BUILD_DIR)/modules/i219probe.ko: src/kernel/drivers/net/i219/probe.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -c $< -o $@
	$(OBJCOPY) --remove-section=.note.gnu.property $@

$(BUILD_DIR)/modules/i219_entry.o: src/kernel/drivers/net/e1000/module.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -DE1000_MODULE_DEVICE=E1000_I219_DEVICE_ID -DE1000_MODULE_NAME='"i219"' -c $< -o $@

$(BUILD_DIR)/modules/i219.ko: $(filter-out $(BUILD_DIR)/modules/e1000_entry.o,$(E1000_MODULE_OBJECTS)) $(BUILD_DIR)/modules/i219_entry.o
	$(LD) -r $^ -o $@
	$(OBJCOPY) --remove-section=.note.gnu.property $@

$(BUILD_DIR)/modules/iwl_%.o: src/kernel/drivers/net/iwl/%.c src/kernel/module/Makefile src/mk/common.mk
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -c $< -o $@

$(BUILD_DIR)/modules/iwlprobe.ko: $(BUILD_DIR)/modules/iwl_probe.o $(BUILD_DIR)/modules/iwl_firmware.o $(BUILD_DIR)/modules/iwl_stage.o $(BUILD_DIR)/modules/iwl_queues.o $(BUILD_DIR)/modules/iwl_context.o $(BUILD_DIR)/modules/iwl_boot.o $(BUILD_DIR)/modules/iwl_radio.o $(BUILD_DIR)/modules/iwl_transport.o $(BUILD_DIR)/modules/iwl_scan.o
	$(LD) -r $^ -o $@
	$(OBJCOPY) --remove-section=.note.gnu.property $@

-include $(E1000_MODULE_OBJECTS:.o=.d)
-include $(addprefix $(BUILD_DIR)/modules/,i219_entry.d i219probe.d iwl_probe.d iwl_firmware.d iwl_stage.d iwl_queues.d iwl_context.d iwl_boot.d iwl_radio.d iwl_transport.d iwl_scan.d)

IWL_DIR := src/kernel/drivers/net/iwl
IWL_TEST_CC := $(CC) -std=c11 -Wall -Wextra -Werror -Isrc/include -Isrc/limine

.PHONY: iwl-check
iwl-check: $(CYCLONE_STACK_OBJECTS) $(if $(IWL_FW_DIR),$(LIVE_ROOT_IMAGE))
	$(IWL_TEST_CC) $(IWL_TEST_CRYPTO) $(IWL_DIR)/test_wpa.c -lcrypto -o $(BUILD_DIR)/test_iwl_wpa
	$(BUILD_DIR)/test_iwl_wpa
	@test -n "$(IWL_FW_DIR)" || { echo "Set IWL_FW_DIR to the firmware directory"; exit 1; }
	$(IWL_TEST_CC) -DKERNEL_SPINLOCK_HOST_TEST $(IWL_DIR)/transport.c $(IWL_DIR)/scan.c $(IWL_DIR)/probe.c $(IWL_DIR)/radio.c $(IWL_DIR)/firmware.c \
		$(IWL_DIR)/test_probe.c $(IWL_DIR)/stage.c $(IWL_DIR)/queues.c $(IWL_DIR)/context.c \
		$(IWL_DIR)/boot.c src/kernel/mm/dma.c $(IWL_DIR)/station.c src/kernel/net/core/netdev.c src/kernel/net/core/netbuf.c \
		src/kernel/net/core/pcc.c src/kernel/core/pcc/program.c \
		$(IWL_TEST_CRYPTO) -DCYCLONE_HOST_TEST -ffunction-sections -fdata-sections -Wl,--gc-sections -no-pie \
		-I$(CYCLONE_PORT_ROOT) -I$(CYCLONE_TCP_ROOT) -I$(CYCLONE_COMMON_ROOT) \
		$(CYCLONE_PORT_ROOT)/cyclone_net.c $(CYCLONE_STACK_OBJECTS) -lcrypto -o $(BUILD_DIR)/test_iwl
	$(BUILD_DIR)/test_iwl $(firstword $(IWL_FW_FILES))
	$(BUILD_DIR)/test_iwl $(firstword $(IWL_FW_FILES)) wpa2
	@set -e; for scenario in tx-timeout tx-failed rejected no-response session-timeout session-denied wrong-queue \
		mcc-149 mcc-fallback mcc-denied mcc-truncated; do \
		$(BUILD_DIR)/test_iwl $(firstword $(IWL_FW_FILES)) "$$scenario"; \
	done
	$(IWL_TEST_CC) $(IWL_DIR)/radio.c $(IWL_DIR)/test_radio.c -o $(BUILD_DIR)/test_iwl_radio
	$(BUILD_DIR)/test_iwl_radio
	$(IWL_TEST_CC) $(IWL_DIR)/firmware.c $(IWL_DIR)/test_firmware.c -o $(BUILD_DIR)/test_iwl_fw
	$(BUILD_DIR)/test_iwl_fw $(firstword $(IWL_FW_FILES))
	$(IWL_TEST_CC) -DKERNEL_SPINLOCK_HOST_TEST $(IWL_DIR)/test_stage.c $(IWL_DIR)/stage.c \
		$(IWL_DIR)/firmware.c $(IWL_DIR)/queues.c $(IWL_DIR)/context.c $(IWL_DIR)/boot.c src/kernel/mm/dma.c -o $(BUILD_DIR)/test_iwl_stage
	$(BUILD_DIR)/test_iwl_stage $(firstword $(IWL_FW_FILES))
	$(IWL_TEST_CC) -DKERNEL_SPINLOCK_HOST_TEST $(IWL_DIR)/transport.c $(IWL_DIR)/test_queues.c $(IWL_DIR)/queues.c \
		src/kernel/mm/dma.c -o $(BUILD_DIR)/test_iwl_queues
	$(BUILD_DIR)/test_iwl_queues
	$(IWL_TEST_CC) -DKERNEL_SPINLOCK_HOST_TEST -ffunction-sections -fdata-sections -Wl,--gc-sections \
		$(ROOT_UTILITY_FLAGS) $(IWL_DIR)/test_root.c $(IWL_DIR)/firmware.c src/kernel/fs/vfs/vfs.c \
		src/kernel/fs/silliconfs/silliconfs.c src/kernel/proc/fd.c src/kernel/module/loader.c \
		-o $(BUILD_DIR)/test_iwl_root
	$(BUILD_DIR)/test_iwl_root $(LIVE_ROOT_IMAGE) $(firstword $(IWL_FW_FILES)) $(IWL_PNVM)

# build the same allocation free crypto objects into the simulator and driver
IWL_TLS := src/user/thirdparty/mbedtls
IWL_CRYPTO_FLAGS := -I$(IWL_DIR) -I$(IWL_TLS)/include -DMBEDTLS_CONFIG_FILE='"iwl_crypto_config.h"'
IWL_PRIMITIVES := aes sha1 ccm block_cipher constant_time
IWL_CRYPTO_OBJS := $(addprefix $(BUILD_DIR)/modules/iwl_tls_,$(addsuffix .o,$(IWL_PRIMITIVES)))
$(BUILD_DIR)/modules/iwl_tls_%.o: $(IWL_TLS)/library/%.c $(IWL_DIR)/iwl_crypto_config.h src/kernel/module/Makefile
	mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) $(IWL_CRYPTO_FLAGS) -c $< -o $@

$(BUILD_DIR)/modules/iwl_wpa.o: MODULE_CFLAGS += $(IWL_CRYPTO_FLAGS)
$(BUILD_DIR)/modules/iwlprobe.ko: $(BUILD_DIR)/modules/iwl_station.o $(BUILD_DIR)/modules/iwl_wpa.o $(IWL_CRYPTO_OBJS)
-include $(IWL_CRYPTO_OBJS:.o=.d) $(BUILD_DIR)/modules/iwl_station.d $(BUILD_DIR)/modules/iwl_wpa.d

IWL_TEST_CRYPTO = $(IWL_CRYPTO_FLAGS) $(IWL_DIR)/wpa.c $(addprefix $(IWL_TLS)/library/,$(addsuffix .c,$(IWL_PRIMITIVES)))
