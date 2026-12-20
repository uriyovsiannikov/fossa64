#include "boot.h"
#include "kernel/timer.h"

/* Intel v2 self-load registers, offsets from BAR0. */
#define BOOT_CTRL 0x000U
#define INT_CAUSE 0x008U
#define INT_MASK 0x00cU
#define FH_INT_CAUSE 0x010U
#define GP_CNTRL 0x024U
#define GIO_CHICKEN 0x100U
#define DBG_HPET 0x240U
#define HAP_WAKE (1U << 19)
#define NO_L0S_RX (1U << 23)
#define FUNC_SCRATCH 0x02cU
#define ROM_START (1U << 7)
#define UCODE_GP1_CLEAR 0x05cU
#define SW_RFKILL (1U << 1)
#define COMMAND_BLOCKED (1U << 2)
#define MAC_SHADOW_CTRL 0x0a8U
#define GEN2_SHADOW_ENABLE 0x800fffffU
#define MBOX_SET 0x088U
#define CONTEXT_ADDR 0x118U
#define IML_ADDR 0x120U
#define IML_SIZE 0x128U
#define HBUS_WRITE_POINTER 0x460U
#define HBUS_RX_QUEUE_0 (512U << 16)
#define AUTO_BOOT (1U << 1)
#define PCI_OWNER (1U << 22)
#define OS_ALIVE (1U << 5)
#define MAC_INIT (1U << 6)
#define MAC_STATUS (1U << 20)
#define MAC_ACCESS (1U << 21)
#define INT_FH_RX (1U << 31)
#define INT_ALIVE (1U << 0)
#define INT_SW_ERROR (1U << 25)
#define INT_HW_ERROR (1U << 29)
#define DMA_STOPPED (1U << 28)
#define DMA_STOP_REQUEST (1U << 29)
#define SOFTWARE_RESET (1U << 31)
#define DMA_STOP_TIMEOUT_NS 100000000ULL
#define DMA_STOP_SETTLE_NS 10000000ULL
#define DMA_STOP_MAX_POLLS 5000000U
#define ALIVE_TIMEOUT_NS 2000000000ULL
#define ALIVE_MAX_POLLS 50000000U
#define COMMAND_TIMEOUT_NS 500000000ULL
#define COMMAND_MAX_POLLS 15000000U
#define MAC_TIMEOUT_NS 25000000ULL
#define MAC_MAX_POLLS 2000000U

/* A PCI ownership request need not be acknowledged by the first read.
 * Poll only while the device is idle. Never start DMA during a reset. */
static bool
take_ownership(volatile uint32_t *bar, uint32_t config)
{
	if (config == UINT32_MAX || (config & AUTO_BOOT))
		return false;
	bar[BOOT_CTRL / 4] = config | PCI_OWNER;
	uint64_t start = timer_monotonic_ns();
	for (unsigned int i = 0; i < 50000; i++) {
		config = bar[BOOT_CTRL / 4];
		if (config == UINT32_MAX || (config & AUTO_BOOT))
			return false;
		if (config & PCI_OWNER) {
			bar[MBOX_SET / 4] = OS_ALIVE;
			return true;
		}
		if (timer_monotonic_ns() - start >= 50000ULL)
			break;
		__asm__ volatile ("pause" : : : "memory");
	}
	return false;
}

/* PCI bus mastering stays disabled throughout reset and MAC preparation.
 * BZ may report DMA_STOPPED (status) for that entire interval. Only an
 * outstanding stop request or reset conflicts with this phase. The kick
 * still requires DMA_STOPPED to clear before publishing any addresses. */
static bool
reset_bz(volatile uint32_t *bar)
{
	uint32_t gp = bar[GP_CNTRL / 4];
	if (gp & (SOFTWARE_RESET | DMA_STOP_REQUEST))
		return false;
	bar[GP_CNTRL / 4] = gp | SOFTWARE_RESET;
	(void)bar[GP_CNTRL / 4]; /* flush posted reset before timing the delay */
	uint64_t start = timer_monotonic_ns();
	for (unsigned int i = 0; i < MAC_MAX_POLLS; i++) {
		uint64_t elapsed = timer_monotonic_ns() - start;
		if (elapsed >= 10000000ULL) {
			gp = bar[GP_CNTRL / 4];
			if (!(gp & (SOFTWARE_RESET | DMA_STOP_REQUEST)))
				return true;
			if (elapsed >= MAC_TIMEOUT_NS)
				break;
		}
		__asm__ volatile ("pause" : : : "memory");
	}
	return false;
}

enum iwl_setup
iwl_boot_prepare(volatile uint32_t *bar, size_t bytes)
{
	if (!bar || bytes < IWL_BOOT_BAR_BYTES)
		return IWL_INVALID_CSR;
	uint32_t config = bar[BOOT_CTRL / 4];
	uint32_t control = bar[GP_CNTRL / 4];
	if (config == UINT32_MAX || control == UINT32_MAX)
		return IWL_INVALID_CSR;
	if ((config & AUTO_BOOT) ||
	    (control & (SOFTWARE_RESET | DMA_STOP_REQUEST)))
		return IWL_BUSY;

	if (!take_ownership(bar, config))
		return IWL_NO_OWNER;
	if (!reset_bz(bar))
		return IWL_RESET_FAILED;
	if (!take_ownership(bar, bar[BOOT_CTRL / 4]))
		return IWL_RECLAIM_FAILED;
	/* Gen2 APM setup before requesting the MAC clock. */
	bar[GIO_CHICKEN / 4] |= NO_L0S_RX;
	bar[DBG_HPET / 4] |= 0xffff0000U;
	bar[BOOT_CTRL / 4] |= HAP_WAKE;
	bar[INT_MASK / 4] = 0;
	bar[INT_CAUSE / 4] = UINT32_MAX;
	bar[FH_INT_CAUSE / 4] = UINT32_MAX;
	control = bar[GP_CNTRL / 4];
	if (control == UINT32_MAX ||
	    (control & (SOFTWARE_RESET | DMA_STOP_REQUEST)))
		return IWL_INVALID_CSR;
	bar[GP_CNTRL / 4] = control | MAC_ACCESS | MAC_INIT;

	uint64_t start = timer_monotonic_ns();
	for (unsigned int poll = 0; poll < MAC_MAX_POLLS; poll++) {
		control = bar[GP_CNTRL / 4];
		if (control == UINT32_MAX ||
		    (control & (SOFTWARE_RESET | DMA_STOP_REQUEST)))
			return IWL_INVALID_CSR;
		if (control & MAC_STATUS)
			return IWL_READY;
		if (timer_monotonic_ns() - start >= MAC_TIMEOUT_NS)
			return IWL_MAC_TIMEOUT;
		__asm__ volatile ("pause" : : : "memory");
	}
	return IWL_MAC_TIMEOUT;
}

/* PCI command readback can precede the corresponding BZ status change. */
bool
iwl_boot_wait_master(volatile uint32_t *bar, size_t bytes)
{
	if (!bar || bytes < GP_CNTRL + sizeof(uint32_t))
		return false;
	uint64_t start = timer_monotonic_ns();
	for (unsigned int i = 0; i < MAC_MAX_POLLS; i++) {
		uint32_t gp = bar[GP_CNTRL / 4];
		if (!(gp & MAC_STATUS) || (gp & (SOFTWARE_RESET | DMA_STOP_REQUEST | ROM_START)))
			return false;
		if (!(gp & DMA_STOPPED))
			return true;
		if (timer_monotonic_ns() - start >= MAC_TIMEOUT_NS)
			break;
		__asm__ volatile ("pause" : : : "memory");
	}
	return false;
}

static bool
reclaim_buffers(struct iwl_boot *boot)
{
	boot->rx = NULL;
	boot->rx_published = false;
	boot->command_ready = false;
	boot->command_sent = false;
	while (boot->owned) {
		if (!dma_device_complete(boot->buffers[boot->owned - 1]))
			return false;
		boot->owned--;
	}
	return true;
}

bool
iwl_boot_stop(struct iwl_boot *boot, volatile uint32_t *bar, size_t bytes)
{
	if (!boot || !bar || bytes < GP_CNTRL + sizeof(uint32_t))
		return false;
	if (!boot->owned)
		return true;
	bar[INT_MASK / 4] = 0;
	uint32_t control = bar[GP_CNTRL / 4];
	if (control == UINT32_MAX || (control & SOFTWARE_RESET))
		return false;

	bar[GP_CNTRL / 4] = control | DMA_STOP_REQUEST;
	uint64_t start = timer_monotonic_ns();
	uint64_t stopped_since = start;
	bool stopped = false;
	for (unsigned int poll = 0; poll < DMA_STOP_MAX_POLLS; poll++) {
		control = bar[GP_CNTRL / 4];
		if (control == UINT32_MAX || !(control & DMA_STOP_REQUEST) ||
		    (control & SOFTWARE_RESET))
			return false;
		uint64_t now = timer_monotonic_ns();
		if (now - start >= DMA_STOP_TIMEOUT_NS)
			return false;
		/* BZ needs a drain interval after acknowledging the stop. */
		if (!(control & DMA_STOPPED)) {
			stopped = false;
		} else if (!stopped) {
			stopped_since = now;
			stopped = true;
		} else if (now - stopped_since >= DMA_STOP_SETTLE_NS) {
			return reclaim_buffers(boot);
		}
		__asm__ volatile ("pause" : : : "memory");
	}
	return false;
}

static bool
acquire(struct iwl_boot *boot, struct dma_buffer buffer, uint64_t expected)
{
	uint64_t address;
	if (!dma_device_acquire(buffer, &address))
		return false;
	boot->buffers[boot->owned++] = buffer;
	return address == expected;
}

static void
write_address(volatile uint32_t *bar, unsigned int offset, uint64_t address)
{
	bar[offset / 4] = (uint32_t)address;
	bar[offset / 4 + 1] = (uint32_t)(address >> 32);
}

bool
iwl_boot_kick(struct iwl_boot *boot, volatile uint32_t *bar, size_t bytes,
    const struct iwl_stage *stage, const struct iwl_queues *queues,
    const struct iwl_context *ctx)
{
	if (!boot || boot->owned || !bar || bytes < IML_SIZE + 4 || !stage ||
	    stage->allocated != IWL_REGION_COUNT + 1 || !stage->iml_size ||
	    !queues || !queues->cpu || !ctx || !ctx->address)
		return false;
	uint32_t control = bar[BOOT_CTRL / 4];
	uint32_t gp = bar[GP_CNTRL / 4];
	if (control == UINT32_MAX || (control & AUTO_BOOT) || !(gp & MAC_STATUS) ||
	    (gp & (SOFTWARE_RESET | DMA_STOP_REQUEST | DMA_STOPPED | ROM_START)))
		return false;

	/* No MMIO writes until every address belongs to the device. */
	if (!acquire(boot, stage->buffers[IWL_LMAC], stage->map.lmac[0]) ||
	    !acquire(boot, stage->buffers[IWL_UMAC], stage->map.umac[0]) ||
	    !acquire(boot, stage->buffers[IWL_PAGING], stage->map.paging[0]) ||
	    !acquire(boot, stage->buffers[IWL_REGION_COUNT], stage->iml_address) ||
	    !acquire(boot, queues->buffer, queues->base) ||
	    !acquire(boot, ctx->buffer, ctx->address)) {
		reclaim_buffers(boot);
		return false;
	}
	/* Drop stale host handshake flags, leaving the physical RF switch
	 * untouched. BZ requires shadow registers before ROM takes over. */
	bar[UCODE_GP1_CLEAR / 4] = SW_RFKILL;
	bar[UCODE_GP1_CLEAR / 4] = COMMAND_BLOCKED;
	bar[INT_CAUSE / 4] = UINT32_MAX;
	/* Clear just the stale BZ software-error latch before this attempt. */
	if (bytes >= BZ_DIAG_BYTES)
		bar[BZ_MSIX_HW_CAUSE / 4] = BZ_SW_ERROR;
	bar[MAC_SHADOW_CTRL / 4] |= GEN2_SHADOW_ENABLE;
	/* Intel context-v2 boot enables ALIVE and RX causes. PCI INTx
	 * delivery remains disabled by the caller while we poll. */
	bar[INT_MASK / 4] = INT_ALIVE | INT_FH_RX;
	write_address(bar, CONTEXT_ADDR, ctx->address);
	write_address(bar, IML_ADDR, stage->iml_address);
	bar[IML_SIZE / 4] = stage->iml_size;
	bar[BOOT_CTRL / 4] = control | AUTO_BOOT;
	/* AUTO_BOOT arms the context. BZ still needs a separate ROM start. */
	bar[FUNC_SCRATCH / 4] = 0x01010101U;
	gp = bar[GP_CNTRL / 4];
	if (!(gp & MAC_STATUS) ||
	    (gp & (SOFTWARE_RESET | DMA_STOP_REQUEST | DMA_STOPPED | ROM_START)))
		return false; /* caller must stop DMA before reclaiming the buffers */
	bar[GP_CNTRL / 4] = gp | ROM_START;
	boot->rx = queues->cpu;
	boot->base = queues->base;
	return true;
}

enum iwl_rx_result
iwl_boot_wait_alive(struct iwl_boot *boot, volatile uint32_t *bar,
    size_t bytes, uint8_t version, struct iwl_alive *alive)
{
	if (!boot || !boot->rx || !bar || bytes < IWL_BOOT_BAR_BYTES ||
	    !alive || version < 6 || version > 8)
		return IWL_RX_INVALID;
	uint64_t start = timer_monotonic_ns();
	for (unsigned int poll = 0; poll < ALIVE_MAX_POLLS; poll++) {
		uint32_t cause = bar[INT_CAUSE / 4];
		if (cause == UINT32_MAX || (cause & (INT_SW_ERROR | INT_HW_ERROR)))
			return IWL_RX_ERROR;
		/* MSI-X cause bits are latched even during legacy polling.
		 * Leave the error pending for the pre-shutdown snapshot. */
		if (bytes >= BZ_DIAG_BYTES && (bar[BZ_MSIX_HW_CAUSE / 4] & BZ_SW_ERROR))
			return IWL_RX_ERROR;
		/* The ALIVE cause signals RFH setup. The RX payload carries status. */
		if (!boot->rx_published && (cause & INT_ALIVE)) {
			bar[INT_MASK / 4] = 0;
			bar[INT_CAUSE / 4] = INT_ALIVE;
			bar[HBUS_WRITE_POINTER / 4] = HBUS_RX_QUEUE_0 | IWL_RX_INITIAL;
			boot->rx_published = true;
		}
		if (boot->rx_published) {
			enum iwl_rx_result result = iwl_poll_alive(boot->rx, version, alive);
			if (result != IWL_RX_PENDING) {
				boot->command_ready = result == IWL_RX_OK && !alive->rfkill;
				return result;
			}
		}
		if (timer_monotonic_ns() - start >= ALIVE_TIMEOUT_NS)
			break;
		__asm__ volatile ("pause" : : : "memory");
	}
	return IWL_RX_TIMEOUT;
}

enum iwl_rx_result
iwl_boot_echo(struct iwl_boot *boot, volatile uint32_t *bar, size_t bytes)
{
	if (!boot || !boot->rx || !boot->command_ready || boot->command_sent ||
	    !bar || bytes < IWL_BOOT_BAR_BYTES ||
	    boot->rx->commands[0].count != 1 ||
	    boot->rx->first_command[0] != IWL_ECHO_CMD ||
	    boot->rx->first_command[1] != IWL_LONG_GROUP)
		return IWL_RX_INVALID;
	unsigned int first = ((const volatile struct iwl_queue_memory *)boot->rx)->rx_head;
	if (first >= IWL_RX_INITIAL)
		return IWL_RX_INVALID;
	uint32_t cause = bar[INT_CAUSE / 4];
	if (cause == UINT32_MAX || (cause & (INT_SW_ERROR | INT_HW_ERROR)))
		return IWL_RX_ERROR;

	boot->command_sent = true;
	bar[HBUS_WRITE_POINTER / 4] = (IWL_CMD_QUEUE << 16) | 1U;
	uint64_t start = timer_monotonic_ns();
	for (unsigned int poll = 0; poll < COMMAND_MAX_POLLS; poll++) {
		cause = bar[INT_CAUSE / 4];
		if (cause == UINT32_MAX || (cause & (INT_SW_ERROR | INT_HW_ERROR)))
			return IWL_RX_ERROR;
		enum iwl_rx_result result = iwl_poll_echo(boot->rx, first);
		if (result != IWL_RX_PENDING)
			return result;
		if (timer_monotonic_ns() - start >= COMMAND_TIMEOUT_NS)
			break;
		__asm__ volatile ("pause" : : : "memory");
	}
	return IWL_RX_TIMEOUT;
}
