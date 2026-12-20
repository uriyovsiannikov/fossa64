#ifndef IWL_CONTEXT_H
#define IWL_CONTEXT_H

#include "queues.h"
#include "stage.h"

struct iwl_context {
	struct dma_buffer buffer;
	uint64_t address;
	void *pages;
	uint32_t sku[3], pnvm_bytes;
};

bool iwl_context_init(struct iwl_context *ctx, uint16_t mac_id,
    const struct iwl_stage *stage, const struct iwl_queues *queues);
uint16_t iwl_context_bz_revision(const struct iwl_context *ctx, uint32_t cnvi);
bool iwl_context_pnvm(struct iwl_context *ctx, const struct iwl_pnvm *image);
bool iwl_publish_pnvm(const struct iwl_context *ctx, const uint32_t sku[3]);
void iwl_context_progress(const struct iwl_context *ctx, uint32_t *stage, uint32_t *ipc);
bool iwl_context_release(struct iwl_context *ctx);

#endif
