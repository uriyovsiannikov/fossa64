RTLD_TEST := $(BUILD_DIR)/rtld-check
.PHONY: rtld-check
rtld-check: check-ovmf $(BUILD_DIR)/kernel.elf $(BUILD_DIR)/initramfs.cpio \
		$(BUILD_DIR)/populate_root $(RUNTIME_FILES) $(DYNAMIC_CRT)
	mkdir -p $(RTLD_TEST)
	$(CC) $(LIBC_CFLAGS) -DPIE_TEST $(DYNAMIC_FLAGS) $(DYNAMIC_CRT) \
		src/user/rtld/test.c $(SHARED_LIBC) -o $(RTLD_TEST)/pie
	mkdir -p $(RTLD_TEST)/stage/usr/bin $(RTLD_TEST)/stage/usr/lib
	$(CC) $(LIBC_CFLAGS) -DPIE_TEST $(subst /libexec/,/usr/lib/,$(DYNAMIC_FLAGS)) $(DYNAMIC_CRT) \
		src/user/rtld/test.c $(SHARED_LIBC) -o $(RTLD_TEST)/stage/usr/bin/package-pie
	install -m 755 $(RTLD) $(RTLD_TEST)/stage/usr/lib/ld-fossa64.so.1
	readelf -lW $(RTLD_TEST)/stage/usr/bin/package-pie | grep -F '/usr/lib/ld-fossa64.so.1]'
	$(CC) $(LIBC_CFLAGS) -DDRIVER $(USER_C_LDFLAGS) $(LIBC_BUILD_DIR)/crt1.o \
		src/user/rtld/test.c $(LIBC_ARCHIVE) -o $(RTLD_TEST)/init
	$(CC) $(LIBC_CFLAGS) -DLIBRARY -shared -nostdlib -Wl,--hash-style=both,-soname,libfixture.so.1 \
		src/user/rtld/test.c $(SHARED_LIBC) -o $(RTLD_TEST)/libfixture.so.1
	$(CC) $(LIBC_CFLAGS) -fno-pic -fno-pie $(DYNAMIC_EXEC_FLAGS) $(DYNAMIC_CRT) \
		src/user/rtld/test.c $(RTLD_TEST)/libfixture.so.1 $(SHARED_LIBC) -o $(RTLD_TEST)/exec
	readelf -lW $(RTLD_TEST)/pie | grep -F '/libexec/ld-fossa64.so.1]'
	readelf -lW $(RTLD_TEST)/exec | grep -F '/libexec/ld-fossa64.so.1]'
	readelf -r $(RTLD_TEST)/exec | grep R_X86_64_COPY
	python3 src/tools/packers/mksilliconfs.py $(RTLD_TEST)/root.img --blocks 8192 --inodes 256
	$(BUILD_DIR)/populate_root $(RTLD_TEST)/root.img $(RTLD_TEST)/init $(RTLD_TEST)/pie \
		--runtime $(RUNTIME_FILES) --stage $(RTLD_TEST)/stage \
		--libc $(RTLD_TEST)/exec --test-library $(RTLD_TEST)/libfixture.so.1
	python3 src/user/rtld/check.py
