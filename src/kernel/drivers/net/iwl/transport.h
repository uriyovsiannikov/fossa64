#ifndef IWL_TRANSPORT_H
#define IWL_TRANSPORT_H
#include "boot.h"

/* One synchronous command in flight. RX notifications can precede its ACK. */
struct iwl_transport {
	struct iwl_boot *boot;
	volatile uint32_t *bar;
	unsigned int read, write, next, pending;
	bool outstanding;
	bool posted[IWL_RX_COUNT];
	uint16_t returned[8];
	uint8_t packet[IWL_RX_BYTES];
	size_t length;
};

bool iwl_transport_open(struct iwl_transport *t, struct iwl_boot *boot,
    volatile uint32_t *bar);
bool iwl_ack(struct iwl_transport *, unsigned int id, unsigned int seq);
bool iwl_send(struct iwl_transport *t, uint8_t group, uint8_t opcode,
    const void *payload, size_t length);
enum iwl_rx_result iwl_receive(struct iwl_transport *t);
#endif
