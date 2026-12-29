#ifndef SCINSTALL_UI_H
#define SCINSTALL_UI_H

#include <stdbool.h>
#include <stddef.h>

struct dual_targets;
enum install_mode { BACK, PREPARED, FREE_SPACE, ERASE };
struct install_options {
	const char *disk;
	const struct dual_targets *targets;
	enum install_mode alongside;
	const char *reason;
	unsigned long long esp_mib, root_mib, start_mib;
};
int ui_layout(const struct install_options *);

struct disk_choice {
	char path[32];
	char model[41];
	char serial[256];
	unsigned long long mib;
	bool writable;
};

bool ui_open(void);
bool ui_active(void);
void ui_close(void);
/* A disk index, UI_DISK_CANCELLED, or negative errno. */
#define UI_DISK_CANCELLED (-256)
int ui_choose_disk(const struct disk_choice *, size_t count);
void ui_reset(void);
void ui_note(const char *);
void ui_progress(const char *label, size_t done, size_t total);
void ui_clear_progress(void);
#define UI_REVIEW_BACK 2
/* 1 confirms, 0 cancels, negative errno reports a read failure. */
int ui_confirm(const char *phrase, enum install_mode mode);
bool ui_reboot(void);
void ui_wait(void);

#endif
