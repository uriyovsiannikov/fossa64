#ifndef IWL_SCAN_H
#define IWL_SCAN_H
#include "boot.h"
#include "radio.h"

/* Exclusive one-shot scan after ALIVE. Caller stops DMA on every return. */
void iwl_scan_once(struct iwl_boot *boot, volatile uint32_t *bar,
    const struct iwl_context *ctx, const struct iwl_alive *alive,
    const struct iwl_radio_config *cfg);
#endif
