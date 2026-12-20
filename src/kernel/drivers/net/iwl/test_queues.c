#include "transport.h"
#include "queues.h"
#include "test_memory.h"

int
main(void)
{
	struct iwl_queues q = {0};
	struct dma_boot_contract contract = {
		.requested_revision_honored = true,
		.loaded_base_revision = DMA_REQUIRED_LIMINE_BASE_REVISION
	};
	assert(dma_init(&contract));
	assert(!iwl_queues_init(&q) && !live);
	fail_at = 1;
	assert(iwl_queues_init(&q) && live == 1);
	assert(!iwl_queues_init(&q));
	assert(q.base == 4096 && (void *)q.cpu == memory + q.base);
	assert(!q.cpu->rx_head);
	for (unsigned int i = 0; i < IWL_RX_COUNT; i++) {
		const struct iwl_rx_desc *desc = &q.cpu->free_rx[i];
		assert(desc->id == i + 1 && !(desc->address & 4095));
		assert(memory + desc->address == q.cpu->data[i]);
		assert(!q.cpu->used_rx[i].id);
	}
	for (size_t i = 0; i < sizeof(q.cpu->commands); i++)
		assert(!((uint8_t *)q.cpu->commands)[i]);
	uint8_t payload[] = {0x78, 0x56, 0x34, 0x12};
	assert(!iwl_prepare_first_command(&q, 1, 3, 0, NULL, sizeof(payload)));
	assert(!iwl_prepare_first_command(&q, 1, 3, 0, payload, 13));
	assert(!q.cpu->commands[0].count);
	assert(iwl_prepare_first_command(&q, 1, 3, 0, payload, sizeof(payload)));
	assert(!iwl_prepare_first_command(&q, 1, 3, 0, NULL, 0));
	assert(q.cpu->commands[0].count == 1 && q.cpu->commands[0].tb[0].length == 12);
	assert(memory + q.cpu->commands[0].tb[0].address == q.cpu->first_command);
	const uint8_t expected[] = {3, 1, 0, 0, 4, 0, 0, 0, 0x78, 0x56, 0x34, 0x12};
	for (size_t i = 0; i < sizeof(expected); i++)
		assert(q.cpu->first_command[i] == expected[i]);
	uint64_t device_addr;
	assert(dma_device_acquire(q.buffer, &device_addr));
	assert(!iwl_prepare_first_command(&q, 1, 3, 0, payload, sizeof(payload)));
	assert(dma_device_complete(q.buffer));
	struct iwl_alive alive;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_PENDING);
	q.cpu->rx_head = 2;
	q.cpu->used_rx[0].id = 1;
	q.cpu->data[0][0] = 4;
	q.cpu->used_rx[1].id = 256;
	uint8_t *p = q.cpu->data[255];
	p[0] = 148;
	p[4] = 1;
	p[8] = 0xfe;
	p[9] = 0xca;
	p[10] = 1;
	p[12] = 100;
	p[16] = 0x31;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_OK);
	assert(alive.rfkill && alive.major == 100 && alive.minor == 0x31);
	assert(iwl_find_alive(&q, 8, &alive) == IWL_RX_INVALID);
	p[8] = 0xad;
	p[9] = 0xde;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_ERROR);
	p[0] = 147;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_INVALID);
	q.cpu->used_rx[1].id = 1;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_INVALID);
	q.cpu->used_rx[1].id = 257;
	assert(iwl_find_alive(&q, 7, &alive) == IWL_RX_INVALID);
	q.cpu->used_rx[1].id = 2;
	p = q.cpu->data[1];
	p[0] = 8;
	p[4] = IWL_ECHO_CMD;
	p[5] = IWL_LONG_GROUP;
	p[7] = 0x80;
	for (size_t i = 0; i < sizeof(payload); i++)
		p[8 + i] = payload[i];
	assert(iwl_poll_echo(q.cpu, 1) == IWL_RX_PENDING);
	p[7] = 0;
	assert(iwl_poll_echo(q.cpu, 2) == IWL_RX_PENDING);
	assert(iwl_poll_echo(q.cpu, 1) == IWL_RX_OK);
	p[8] ^= 1;
	assert(iwl_poll_echo(q.cpu, 1) == IWL_RX_INVALID);
	p[0] = 4;
	assert(iwl_poll_echo(q.cpu, 1) == IWL_RX_INVALID);
	assert(iwl_poll_echo(q.cpu, 3) == IWL_RX_INVALID);
	static struct iwl_transport t;
	uint32_t bar[IWL_BOOT_BAR_BYTES / 4] = {[0x24/4] = (1U<<20) | (1U<<27)};
	struct iwl_boot boot = {.rx = q.cpu, .base = q.base, .command_ready = true};
	assert(iwl_transport_open(&t, &boot, bar));
	assert(!iwl_transport_open(&t, &boot, bar));
	for (unsigned int i = 0; i < 1024; i++) {
		unsigned int slot = i % IWL_RX_COUNT;
		unsigned int id = i % IWL_RX_INITIAL + 1;
		assert(q.cpu->free_rx[slot].id == id);
		assert(memory + q.cpu->free_rx[slot].address == q.cpu->data[id-1]);
		q.cpu->data[id-1][0] = 4;
		q.cpu->data[id-1][1] = 0;
		q.cpu->used_rx[slot] = (struct iwl_rx_done){.id = id};
		q.cpu->rx_head = (slot + 1) % IWL_RX_COUNT;
		assert(iwl_receive(&t) == IWL_RX_OK);
		assert(iwl_receive(&t) == IWL_RX_PENDING);
	}
	assert(bar[0x460/4] == ((512U << 16) | IWL_RX_INITIAL));
	for (unsigned int i = 0; i <= 65536; i++) {
		assert(iwl_send(&t, 3, 8, payload, sizeof(payload)));
		assert(bar[0x460/4] == ((i+1) & 65535));
		assert(q.cpu->radio_commands[i % IWL_CMD_COUNT][2] == (i & 255));
		assert(!iwl_send(&t, 3, 8, payload, sizeof(payload)));
		assert(!iwl_ack(&t, 0x308, (i & 255) | 0x8000));
		assert(!iwl_ack(&t, 0x309, i & 255));
		assert(iwl_ack(&t, 0x308, i & 255));
	}
	q.cpu->rx_head = 2;
	q.cpu->used_rx[0].id = q.cpu->used_rx[1].id = 1;
	assert(iwl_receive(&t) == IWL_RX_OK);
	assert(iwl_receive(&t) == IWL_RX_INVALID);
	assert(iwl_queues_release(&q) && !live && !q.cpu);
	assert(iwl_queues_release(&q));
}
