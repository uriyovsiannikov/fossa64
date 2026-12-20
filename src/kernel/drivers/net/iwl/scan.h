#ifndef IWL_SCAN_H
#define IWL_SCAN_H
#include "boot.h"
#include "radio.h"

/* True only after a persistent station has taken ownership of boot DMA. */
bool iwl_scan_once(struct iwl_boot *boot, volatile uint32_t *bar,
    const struct iwl_context *ctx, const struct iwl_alive *alive,
    const struct iwl_radio_config *cfg, bool persist);
#endif
