#ifndef _SYS_FOSSA64_H
#define _SYS_FOSSA64_H

#include <stddef.h>
#include <abi/pcc.h>

#include <abi/framebuffer.h>
#include <abi/input.h>
#include <abi/power.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Native extensions return zero on success, or -1 with errno on failure.
 * Module loading returns no ID; unloading takes the registered module name. */
int os_module_load(const char *path);
int os_module_unload(const char *name);
/* Intersect the process policy with a PSC v1 (numbers) or v2 (numbers and
 * scalar arguments) program. The restriction is inherited, irreversible
 * and prevents execution of set-ID binaries. */
int os_pcc_restrict(const void *image, size_t size);
/* Require a matching or stronger certificate on every future exec.
 * The requirement survives fork and exec. It leaves current calls alone. */
int os_pcc_require_exec(const void *image, size_t size);
/* Preflight a main ELF against an active contract. Successful preflight
 * leaves permissions and counters unchanged. Exec rechecks the file. */
int os_pcc_check_exec(const char *path);
/* Preflight a prospective syscall filter and main ELF together. A required
 * executable proof is checked independently of the proposed filter. */
int os_pcc_check_launch(const char *path, const void *image, size_t size);
int os_power_control(unsigned int command);
int os_framebuffer_info(struct os_framebuffer_info *info);
int os_framebuffer_present_rect(const struct os_framebuffer_rect *rect);
/* Input polls return 1 for one event, 0 if empty, or -1 with errno. */
int os_keyboard_poll(struct os_keyboard_event *event);
int os_mouse_poll(struct os_mouse_event *event);

#ifdef __cplusplus
}
#endif

#endif
