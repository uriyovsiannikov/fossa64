#include "transport.h"

#define HBUS_WRITE_POINTER (0x460 / 4)
#define RX_QUEUE (512U << 16)
#define RX_MASK (IWL_RX_COUNT - 1U)

static bool
running(volatile uint32_t *bar)
{
	uint32_t gp = bar[0x024 / 4];
	return gp != UINT32_MAX && (gp & (1U << 20)) && (gp & (1U << 27)) &&
	    !(bar[0x008 / 4] & ((1U << 25) | (1U << 29)));
}

bool
iwl_transport_open(struct iwl_transport *t, struct iwl_boot *boot,
    volatile uint32_t *bar)
{
	if (!t || !boot || !boot->rx || !boot->command_ready ||
	    boot->command_sent || !bar || !running(bar))
		return false;
	boot->command_sent = true; /* exclusive with the one-shot ECHO path */
	t->boot = boot;
	t->bar = bar;
	t->outstanding = false;
	t->read = t->next = t->pending = 0;
	t->write = IWL_RX_INITIAL;
	for (unsigned int i = 0; i < IWL_RX_COUNT; i++)
		t->posted[i] = i < IWL_RX_INITIAL;
	return true;
}

bool
iwl_send(struct iwl_transport *t, uint8_t group, uint8_t opcode,
    const void *payload, size_t length)
{
	struct iwl_queue_memory *q = t->boot->rx;
	unsigned int slot = t->next % IWL_CMD_COUNT;
	struct iwl_cmd_header header = {
		.group = group, .opcode = opcode, .sequence = t->next & 255U, .length = length
	};
	size_t stride = sizeof(q->radio_commands[0]);
	if (!payload || length > stride - sizeof(header) ||
	    t->outstanding ||
	    !running(t->bar))
		return false;
	uint8_t *out = q->radio_commands[slot];
	for (size_t i = 0; i < sizeof(header); i++)
		out[i] = ((const uint8_t *)&header)[i];
	for (size_t i = 0; i < length; i++)
		out[sizeof(header) + i] = ((const uint8_t *)payload)[i];

	/* Only fill unpublished slots. BZ requires the first 20 bytes in TB0. */
	uint64_t addr = t->boot->base + offsetof(struct iwl_queue_memory, radio_commands)
	    + slot * stride;
	struct iwl_cmd_desc *d = &q->commands[slot];
	size_t total = sizeof(header) + length;
	size_t first = total > IWL_CMD_FIRST_TB ? IWL_CMD_FIRST_TB : total;
	d->tb[0] = (struct iwl_cmd_tb){ first, addr };
	if (first < total)
		d->tb[1] = (struct iwl_cmd_tb){ total - first, addr + first };
	d->count = first < total ? 2 : 1;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	t->outstanding = true;
	t->next = (t->next + 1U) & 0xffffU;
	t->bar[HBUS_WRITE_POINTER] = t->next;
	return true;
}

/* The firmware may send notifications before returning its command buffer. */
bool
iwl_ack(struct iwl_transport *t, unsigned int id, unsigned int seq)
{
	if (!t->outstanding || seq != ((t->next - 1U) & 255U))
		return false;
	const uint8_t *cmd = t->boot->rx->radio_commands[seq % IWL_CMD_COUNT];
	if (id != (cmd[0] | (unsigned int)cmd[1] << 8) &&
	    !(cmd[1] == IWL_LONG_GROUP && id == cmd[0]))
		return false;
	t->outstanding = false;
	return true;
}

enum iwl_rx_result
iwl_receive(struct iwl_transport *t)
{
	if (!running(t->bar))
		return IWL_RX_ERROR;
	volatile struct iwl_queue_memory *q = t->boot->rx;
	unsigned int head = q->rx_head;
	if (head >= IWL_RX_COUNT ||
	    ((head - t->read) & RX_MASK) > IWL_RX_INITIAL - t->pending)
		return IWL_RX_INVALID;
	if (head == t->read)
		return IWL_RX_PENDING;
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	unsigned int id = q->used_rx[t->read].id;
	if (!id || id > IWL_RX_COUNT || !t->posted[id - 1] ||
	    (q->used_rx[t->read].flags & 1))
		return IWL_RX_INVALID;

	/* BZ uses one packet per completion. Copy before returning its page. */
	const volatile uint8_t *data = q->data[id - 1];
	unsigned int len = (data[0] | data[1] << 8) & 0x3fffU;
	if (len < 4 || len > IWL_RX_BYTES - 4)
		return IWL_RX_INVALID;
	t->length = len - 4;
	for (unsigned int i = 0; i < len; i++)
		t->packet[i] = data[4 + i];
	t->read = (t->read + 1) & RX_MASK;
	t->posted[id - 1] = false;
	t->returned[t->pending++] = id;
	if (t->pending == 8) {
		uint64_t base = t->boot->base + offsetof(struct iwl_queue_memory, data);
		for (unsigned int i = 0; i < 8; i++) {
			unsigned int index = t->returned[i] - 1;
			q->free_rx[t->write+i].address = base + index * IWL_RX_BYTES;
			q->free_rx[t->write+i].id = index + 1;
			t->posted[index] = true;
		}
		t->pending = 0;
		t->write = (t->write + 8) & RX_MASK;
		__atomic_thread_fence(__ATOMIC_RELEASE);
		t->bar[HBUS_WRITE_POINTER] = RX_QUEUE | t->write;
	}
	return IWL_RX_OK;
}
