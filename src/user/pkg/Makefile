# Native package client and shared support for sysupgrade.
PKG_DIR := src/user/pkg
PKG_COMMON := $(PKG_DIR)/format.c $(PKG_DIR)/sha256.c $(PKG_DIR)/io.c
PKG_CLIENT := $(PKG_DIR)/pkg.c $(PKG_DIR)/http.c $(PKG_DIR)/tls.c $(PKG_COMMON)
PKG_HEADERS := $(wildcard $(PKG_DIR)/*.h)
PKG_OBJECTS := $(patsubst $(PKG_DIR)/%.c,$(BUILD_DIR)/pkg/%.o,$(PKG_CLIENT))
PKG_TLS_FLAGS := -Isrc/user/thirdparty/mbedtls/include \
	-Isrc/user/thirdparty/mbedtls/fossa64 \
	-DMBEDTLS_CONFIG_FILE='"fossa64_mbedtls_config.h"'
PKG_TLS_LIBS := $(addprefix $(BUILD_DIR)/mbedtls/,libmbedtls.a libmbedx509.a libmbedcrypto.a)

.PHONY: $(BUILD_DIR)/mbedtls/.pkg-ready
$(BUILD_DIR)/mbedtls/.pkg-ready: $(LIBC_ARCHIVE)
	sh src/tools/builders/build_mbedtls.sh

$(BUILD_DIR)/pkg/%.o: $(PKG_DIR)/%.c $(PKG_HEADERS) $(LIBC_ARCHIVE) src/mk/common.mk src/user/pkg/Makefile
	mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(PKG_TLS_FLAGS) -MMD -MP -I$(PKG_DIR) -c $< -o $@

$(BUILD_DIR)/coreutils/pkg.elf: $(PKG_OBJECTS) $(DYNAMIC_CRT) \
		$(SHARED_LIBC) $(BUILD_DIR)/mbedtls/.pkg-ready src/user/Makefile
	mkdir -p $(@D)
	$(CC) $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		$(PKG_OBJECTS) -Wl,--start-group $(PKG_TLS_LIBS) $(SHARED_LIBC) \
		-Wl,--end-group -lgcc -o $@

-include $(PKG_OBJECTS:.o=.d)
