// SPDX-License-Identifier: BSD-2-Clause
/* Exercise real PCI enumeration, config checks, MMIO leases and the probe
 * with synthetic ECAM and register pages on the build host. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "kernel/i915.h"
#include "abi/drm.h"
#include "kernel/errno.h"
#include "guc.h"
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/lapic.h"
#include "arch/x86_64/pci_resource.h"
#include "kernel/framebuffer_device.h"
#include "kernel/log.h"
#include "kernel/heap.h"
#include "kernel/timer.h"
#include "display.h"
#include "scanout.h"
#include "test_edid.h"
#include "kernel/vmm.h"

#define ECAM_BASE 0xe0000000U
#define GSM_BASE 0x70000000ULL
#define REG_BASE 0x4018000000ULL
#define PAGE 4096U

static _Alignas(PAGE) uint32_t ecam[(1 << 20) / 4];
static _Alignas(PAGE) uint64_t window[64 * PAGE / 8];
static uint64_t pages[64];
static bool writable_gsm, written[64], fail_second;
static interrupt_handler handler;
static uint32_t *tile, *de, *irq_tile;
static bool frame_msi;
static bool timeout_irq, injecting, silent_irq;
static unsigned eois, vblanks, losses;
void drm_vblank_signal(bool valid, uint32_t seq, uint64_t ns)
{
	(void)seq;
	if (valid) {
		assert(ns);
		vblanks++;
	} else {
		losses++;
	}
}
uint32_t lapic_id(void) { return 3; }
void lapic_eoi(void) { eois++; }
bool interrupt_register_handler(uint8_t vector, interrupt_handler fn)
{
	assert(vector == PCI_ARL_DISPLAY_VECTOR && !handler);
	handler = fn;
	return true;
}

static void inject_irq(uint32_t cause)
{
	struct interrupt_frame frame = {.vector = PCI_ARL_DISPLAY_VECTOR};
	assert(irq_tile[2] == 0x80000000 && de[0x200 / 4] == 0x80000000);
	assert(de[0x40c / 4] == 1 && !(de[0x404 / 4] & 1));
	irq_tile[2] |= 1;
	irq_tile[4] = 1U << 16;
	de[0x200 / 4] |= 1U << 16;
	de[0x408 / 4] = cause;
	injecting = true;
	assert(handler(&frame) == &frame);
	injecting = false;
}

static unsigned write_maps;
static unsigned mapped, aux_maps, sends;
static uint32_t published;
static bool have_edid;
static bool changed_entry, invalid_local, opaque_local, fragmented, occupied;
#define FRAME_PITCH 12480U
#define FRAME_PAGES ((FRAME_PITCH * 2080 + PAGE - 1) / PAGE)
static unsigned allocations, pins, guc_pages;
static enum i915_probe_mode mode = I915_DISPLAY;
static unsigned fw_page = 0xfc000, ads_shift;
static bool block_fw, relocate, frame_auth_loss, frame_stall, frame_reset, frame_short;
static unsigned frame_wake_ticks, completion_delay;
static uint32_t *pending_completion, pending_value;
static bool close_timeout;
static bool pinning_guc, presenting, runtime;
static unsigned boot_surface = 0x200000;
static void model_present_ct(void);
static unsigned fail_guc_pin;
bool dma_identity_addressing_available(void) { return true; }
bool shm_object_create(size_t count, struct shm_object **out)
{
	assert((runtime && ((count == FRAME_PAGES && allocations <= 3) || (count == 45 && (allocations == 4 || allocations == 5)))) || (count && count == guc_pages && !allocations) || (count == FRAME_PAGES && allocations < 2) || (count == 38 && allocations == 2));
	pinning_guc = count == guc_pages;
	struct shm_object *o = calloc(1, sizeof(*o) + count * sizeof(uint64_t));
	assert(o);
	o->page_count = count;
	for (size_t i = 0; i < count; i++)
		o->pages[i] = 0x100000000ULL + ((allocations == 5 ? 6 : allocations) * FRAME_PAGES + i) * PAGE;
	/* Scatter G2H pages 1 and 3. The boot response stays on page 0. */
	if (presenting && pinning_guc && mode == I915_BCS_PRESENT) {
		uint64_t last = o->pages[count - 1];
		o->pages[count - 1] = o->pages[count - 3];
		o->pages[count - 3] = last;
	}
	allocations++;
	*out = o;
	return true;
}
static bool reject_import;
bool shm_object_retain(struct shm_object *o)
{
	assert(o->references == 1);
	if (reject_import)
		return false;
	o->references++;
	return true;
}
bool shm_object_release(struct shm_object *o)
{
	if (o->references) {
		assert(o->references == 2);
		o->references--;
		return true;
	}
	assert(allocations);
	free(o);
	allocations--;
	return true;
}
bool pmm_dma_pin_contiguous(uint64_t address, size_t count)
{
	assert(count == 1 && address >= 0x100000000ULL);
	if (pinning_guc && pins + 1 == fail_guc_pin)
		return false;
	pins++;
	return true;
}
bool pmm_dma_unpin_contiguous(uint64_t address, size_t count)
{
	assert(pins && count == 1 && address >= 0x100000000ULL);
	pins--;
	return true;
}
static unsigned scan_pages;

static _Alignas(PAGE) uint8_t test_ram[(6 * FRAME_PAGES + 45) * PAGE];
uint64_t vmm_hhdm_offset(void) { return (uintptr_t)test_ram - 0x100000000ULL; }

void framebuffer_device_set_refresh(uint32_t millihz)
{
	assert(!published && millihz);
	published = millihz;
}
static uint32_t source = (3119U << 16) | 2079;
static uint32_t scalers[2];
static bool indexed, slow, zero_n, psr, psr2, vrr;
static bool dsc_nack;
static uint32_t lane_status = 0x00777701;
static volatile uint32_t *aux_regs, *frame_counter;
static uint64_t frame_time;
static unsigned frame_step = 1;
static volatile uint32_t *wake_ack, *wake_req, *render_ack, *render_req;
static unsigned wake_maps, wake_ticks;
static uint32_t *dma_ctrl, dma_initial, guc_initial = 0x8000f00a;
static bool finish_dma;
static struct boot_info boot;
static unsigned expected_dma;
static bool bcs_trial;
static enum { COPY_OFF, COPY_OK, COPY_TIMEOUT, COPY_CORRUPT, COPY_SEQNO,
    COPY_ENABLE, COPY_DISABLE, COPY_STALE, COPY_AUTH } copy_case;
static enum { DAMAGE_OFF, DAMAGE_OK, DAMAGE_TIMEOUT, DAMAGE_OUTSIDE, DAMAGE_OVERLAP,
    DAMAGE_SEQNO, DAMAGE_TAIL, DAMAGE_STALL } damage;
static unsigned updates;
static void test_pinned_copy(void);
static void model_update(unsigned slot);
static uint32_t *model_ggtt(uint32_t address);
static bool registration_mode(void) { return mode == I915_BCS_REGISTER || mode == I915_BCS_COPY || mode == I915_BCS_DAMAGE || mode == I915_BCS_PRESENT; }
static enum { REG_OFF, REG_OK, REG_STALL, REG_NO_EVENT, REG_BAD_ID, REG_BAD_TYPE,
    REG_BAD_TAIL, REG_AUTH, REG_CT_TIMEOUT } reg_case;
static bool ct_mode(void) { return mode == I915_GUC_CT || mode == I915_BCS_PIN || registration_mode(); }
static bool load_mode(void) { return mode == I915_GUC_LOAD || ct_mode(); }
static bool pin_mode(void) { return mode == I915_GUC_PIN || load_mode(); }
static enum { PIN_ONLY, LOAD_OK, DMA_TIMEOUT, BOOT_TIMEOUT, BAD_AUTH } upload_case;
static uint32_t *pm;
static unsigned starts, clears, ticks;

static uint32_t *gdrst, *guc_status;

static enum { NO_CT, CT_OK, CT_FAIL, CT_TIMEOUT, CT_AUTH, CT_RETRY, CT_KEY } ct_case;
static unsigned requests, ct_base;

static enum { RING_OK, RING_FENCE, RING_SHORT, RING_OVERFLOW, RING_TIMEOUT,
    RING_FAILURE, RING_ORIGIN, RING_RETRY, RING_STATUS } ring_case;
static unsigned context_requests, delayed_polls;
static bool delayed_head, stuck_head, pending_event, partial_head;

static uint32_t *ct_page(unsigned index)
{
	return (void *)(test_ram + (guc_pages - 6 + index) * PAGE);
}

static void emulate_ring(void)
{
	uint32_t *tx = ct_page(0), *rx = tx + 512;
	uint32_t *send = ct_page(1), *recv = ct_page(2);
	if (sends) {
		assert(registration_mode() && sends == 1 && rx[0] == rx[1]);
		if (!context_requests++) {
			const uint32_t expected[] = {0x2000c, 0x20004502, 1, 1, 3, 1,
			    0, 0, 0, 0, 0, (ct_base - 6 * PAGE) | 0x11d, 0};
			assert(tx[0] == 3 && tx[1] == 16);
			assert(!memcmp(send + 3, expected, sizeof(expected)));
			if (reg_case != REG_STALL)
				tx[0] = 16;
			return;
		}
		if (copy_case) {
			unsigned pos = tx[0], fence = context_requests + 1;
			if (damage == DAMAGE_TAIL && context_requests >= 3)
				fence++;
			if (send[pos + 1] == 0x20001000) {
				assert(damage && updates < 2 && pos == 20 + 3 * updates);
				assert(rx[0] == 6 && tx[1] == pos + 3 && send[pos + 2] == 1);
				assert(send[pos] == ((fence << 16) | 2));
				updates++;
				if (damage != DAMAGE_STALL) {
					tx[0] = pos + 3;
					model_update(updates);
				}
				return;
			}
			if (context_requests == 4 + updates) {
				assert(pos == 24 + 3 * updates && tx[1] == pos + 3 && rx[0] == 10);
				assert(send[pos] == ((fence << 16) | 2) &&
				    send[pos + 1] == 0x20004503 && send[pos + 2] == 1);
				tx[0] = pos + 3;
				recv[10] = 2;
				recv[11] = 0x90004600;
				recv[12] = 1;
				rx[1] = 13;
				return;
			}
			assert(context_requests == 2 || context_requests == 3 + updates);
			bool enable = context_requests == 2;
			unsigned event = enable ? 2 : 6;
			assert(pos == (enable ? 16 : 20 + 3 * updates) && tx[1] == pos + 4 && rx[0] == event);
			assert(send[pos] == ((fence << 16) | 3));
			assert(send[pos + 1] == 0x20001001 && send[pos + 2] == 1 && send[pos + 3] == enable);
			tx[0] = pos + 4;
			if ((enable && copy_case == COPY_ENABLE) || (!enable && copy_case == COPY_DISABLE))
				return;
			recv[event] = 3;
			recv[event + 1] = 0x90001002;
			recv[event + 2] = 1;
			recv[event + 3] = enable;
			rx[1] = event + 4;
			if (enable) {
				test_pinned_copy();
				if (damage == DAMAGE_TAIL)
					model_ggtt(ct_base - 5 * PAGE)[7] = 0;
			}
			return;
		}
		assert(context_requests == 2 && tx[0] == 16 && tx[1] == 19);
		assert(send[16] == 0x30002 && send[17] == 0x20004503 && send[18] == 1);
		tx[0] = 19;
		if (reg_case == REG_NO_EVENT)
			return;
		recv[2] = 2;
		recv[3] = reg_case == REG_BAD_TYPE ? 0xf0004600 : 0x90004600;
		recv[4] = reg_case == REG_BAD_ID ? 2 : 1;
		rx[1] = reg_case == REG_BAD_TAIL ? 4096 : 5;
		return;
	}
	assert(!sends++ && ct_case == CT_OK);
	assert(!tx[0] && tx[1] == 3 && !tx[2] && !rx[0] && !rx[1] && !rx[2]);
	assert(send[0] == 0x10002 && send[1] == 0x40 && !send[2] && !send[3]);
	tx[0] = delayed_head || stuck_head ? 0 : partial_head ? 1 : 3;
	if (copy_case == COPY_STALE)
		model_ggtt(ct_base - PAGE)[0] = 1;
	if (ring_case == RING_TIMEOUT)
		return;
	recv[0] = ring_case == RING_FENCE ? 0x20001 : 0x10001;
	recv[1] = ring_case == RING_FAILURE ? 0xe0000002 :
	    ring_case == RING_ORIGIN ? 0x70000000 :
	    ring_case == RING_RETRY ? 0xd0000000 : 0xf0000000;
	rx[2] = ring_case == RING_STATUS;
	rx[1] = ring_case == RING_SHORT ? 1 : ring_case == RING_OVERFLOW ? 4096 : 2;
	if (pending_event) {
		recv[2] = 1;
		recv[3] = 0x90008003;
		rx[1] = 4;
	}
}

static void emulate_mailbox(void)
{
	uint32_t *notify = &tile[0x1f0 / 4], *msg = &tile[0x240 / 4];
	if (!*notify) {
		if (pending_completion) {
			assert((*wake_ack & *render_ack & 1) && *wake_req == 0x10001);
			assert(frame_counter[(0x19c - 0x40) / 4] ==
			    frame_counter[(0x1ac - 0x40) / 4]);
		}
		if (pending_completion && !--completion_delay) {
			*pending_completion = pending_value;
			pending_completion = NULL;
		}
		if (delayed_head && sends && ct_page(0)[512] == 2 && ++delayed_polls == 4)
			ct_page(0)[0] = 3;
		if (*msg == 0xb0000000)
			*msg = 0xf0000001;
		return;
	}
	assert(*notify == 1 && *guc_status == 0x8000f00a && !*dma_ctrl && !*gdrst);
	assert((*render_ack & *wake_ack & 1) && *wake_req == 0x10001);
	*notify = 0;
	if (runtime) {
		model_present_ct();
		return;
	}
	if (requests == 7) {
		emulate_ring();
		return;
	}
	unsigned i = requests++;
	if (ct_case == CT_RETRY)
		i = 0;
	assert(i <= 6);
	if (i == 6) {
		assert(msg[0] == 0x4509 && msg[1] == 1);
		msg[0] = 0xf0000000;
		return;
	}
	const unsigned keys[] = {0x906, 0x905, 0x907, 0x903, 0x902, 0x904};
	const unsigned values[] = {ct_base + 2048, ct_base + 8192, 16384, ct_base, ct_base + 4096, 4096};
	assert(msg[0] == 0x508 && msg[1] == ((keys[i] << 16) | (i % 3 == 2 ? 1 : 2)));
	assert(msg[2] == values[i] && !msg[3]);
	if (ct_case == CT_TIMEOUT)
		return;
	if (ct_case == CT_RETRY)
		msg[0] = 0xd0000000;
	else if (ct_case == CT_FAIL && i == 3)
		msg[0] = 0xe0000002;
	else if (ct_case == CT_KEY && i == 2)
		msg[0] = 0xf0000000;
	else
		msg[0] = i == 1 ? 0xb0000000 : 0xf0000001;
}

static void emulate_upload(void)
{
	if (*dma_ctrl == 0x110011) {
		assert(!starts++ && !*gdrst && *guc_status == 1 && pm && *pm == 1);
		assert((*render_ack & *wake_ack & 1) && *wake_req == 0x10001);
		assert(guc_status[0xee8 / 4] == 1); /* Gen12 pre-CT GGTT invalidation */
		assert(guc_status[0x64 / 4] == 0x8602);
		assert(guc_status[0x180 / 4 + 3] == (registration_mode() ? 0U : 0x4000U));
		assert(guc_status[0x180 / 4 + 5] == ((0x12000000 + ads_shift * PAGE) >> 11));
		assert(guc_status[0x200 / 4] == (0x12000 + ads_shift - 276) * PAGE);
		assert(dma_ctrl[-5] == fw_page * PAGE && !dma_ctrl[-4]);
		assert(dma_ctrl[-3] == 0x2000 && dma_ctrl[-2] == 0x70000);
		assert(dma_ctrl[-1] == expected_dma);
		*dma_ctrl = upload_case == DMA_TIMEOUT ? 0x11 : 0x10;
	} else if (*dma_ctrl == 0x100000) {
		assert(starts == 1 && !clears++);
		*dma_ctrl = upload_case == DMA_TIMEOUT ? 1 : 0;
	} else if (clears && ++ticks == 4 && upload_case != BOOT_TIMEOUT) {
		*guc_status = upload_case == BAD_AUTH ? 0x400000a0 : 0x8000f00a;
	}
}


static unsigned reset_commands;
static bool guc_occupied, dirty_gsm, firmware_mapping;
static unsigned zero_run;

static unsigned spacing;
static uint64_t initial_pte(unsigned index)
{
	if (!dirty_gsm)
		return 0;
	if (zero_run && (index - 0x90000U < zero_run || index == 0x10201 ||
	    index == 0x12001 || index == 0xfc000))
		return 0;
	bool primary_data = index >= 0x12000 && index < ARL_GUC_END_PAGE;
	bool alternate_data = index >= ARL_GUC_ALT_FIRST && index < ARL_GUC_ALT_SPLIT;
	bool primary_fw = index >= ARL_GUC_FW_GUARD && index < ARL_GUC_FW_GUARD + ARL_GUC_FW_COUNT;
	bool alternate_fw = index >= ARL_GUC_ALT_SPLIT && index < ARL_GUC_ALT_END;
	if (spacing && index >= ARL_GUC_END_PAGE && index < 524288 &&
	    !((index - ARL_GUC_END_PAGE) % spacing))
		return 0x100000001ULL;
	if (index == 65536 || (firmware_mapping && (primary_data || alternate_data) && !(index % 256)) ||
	    (block_fw && (primary_fw || alternate_fw)) ||
	    (relocate && (primary_fw || (primary_data && !(index % 256)) ||
	    index == ARL_GUC_ALT_FW || index == ARL_GUC_ALT_RSA)) ||
	    (!relocate && fw_page != 0xfc000 && index == ARL_GUC_FW_GUARD) ||
	    (ads_shift && index == 0x12000))
		return 0x100000001ULL;
	return 0x9754200000000000ULL | (index * 0x92345ULL);
}
static enum { RESET_ACK, RESET_HANG, RESET_NO_MIA, RESET_RACE } reset_reply;
static enum { WAKE_OK, BUSY, RENDER_BUSY, RENDER_TIMEOUT, RENDER_STUCK, RENDER_LOST, NO_ACK, STUCK, UNLOCKED, SMALL, OVERFLOW,
    PRIVILEGED, BAD_READ, RESET_BUSY, RESET_DONE, RESET_INVALID, RESET_DURING, MAP_FAIL } wake_case;

uint64_t timer_tsc_frequency(void) { return 1000000000; }

uint64_t timer_monotonic_ns(void)
{
	static uint64_t time;
	if (wake_req && !(runtime && *wake_req == 0x10000 && !(*wake_ack & 1))) {
		assert(wake_ack && (*wake_req == 0x10001 || *wake_req == 0x10000));
		assert(render_ack && render_req && *render_req == *wake_req);
		if (*render_req == 0x10001 && wake_case != RENDER_TIMEOUT)
			*render_ack |= 1;
		if (*render_req == 0x10000 && wake_case != RENDER_STUCK)
			*render_ack &= ~1U;
		if ((mode == I915_GUC_RESET || pin_mode()) && *gdrst && *wake_req == 0x10001) {
			assert(*gdrst == 8 || (reset_reply == RESET_RACE && *gdrst == 1));
			if (!reset_commands) {
				assert(*gdrst == 8 && (*wake_ack & *render_ack & 1));
				assert(!*dma_ctrl && !*guc_status);
				reset_commands++;
				if (reset_reply == RESET_ACK)
					*guc_status = 1;
				if (reset_reply != RESET_HANG)
					*gdrst = reset_reply == RESET_RACE ? 1 : 0;
			} else {
				assert(reset_reply == RESET_HANG || reset_reply == RESET_RACE);
			}
		}
		if (load_mode())
			emulate_upload();
		if (runtime && *wake_req == 0x10001 && ++frame_wake_ticks == 4 &&
		    !frame_auth_loss && !frame_stall)
			*guc_status = 0x8000f00a;
		if (ct_mode() && tile)
			emulate_mailbox();
		if (wake_case == RENDER_LOST && ++wake_ticks >= 2)
			*render_ack &= ~1U;
		if (wake_case == RESET_DONE && ++wake_ticks == 4)
			*gdrst = 0;
		if (wake_case == RESET_DURING && ++wake_ticks == 2)
			*gdrst = 8;
		if (finish_dma && ++wake_ticks == 5)
			*dma_ctrl &= ~1U;
		if (*wake_req == 0x10001 && wake_case != NO_ACK)
			*wake_ack |= 1;
		if (*wake_req == 0x10000 && wake_case != STUCK)
			*wake_ack &= ~1U;
		return time += 50000;
	}
	if (!aux_regs) {
		assert(frame_counter);
		uint64_t period = slow ? 16666667 : 8333333;
		frame_time += 50000;
		uint32_t old = *frame_counter;
		*frame_counter = UINT32_MAX - 1U + frame_step * (frame_time / period);
		if ((mode == I915_FLIP || runtime) && old != *frame_counter)
			frame_counter[(0x1ac - 0x40) / 4] = frame_counter[(0x19c - 0x40) / 4];
		if (handler && !injecting && !timeout_irq && old != *frame_counter &&
		    irq_tile && (irq_tile[2] & 0x80000000))
			inject_irq(1);
		return time += 50000;
	}
	volatile uint32_t *r = aux_regs;
	assert(r);
	if (r[0] & (1U << 19))
		r[0] |= 1U << 18;
	if (r[0] & (1U << 31)) {
		sends++;
		uint32_t header = r[1];
		unsigned bytes = (header & 255) + 2;
		r[0] = 0x400c0000 | (bytes << 20);
		switch (header) {
		case 0x9000000f:
			r[1] = 0x00121484;
			r[4] = 0x80;
			break;
		case 0x9022000f:
			r[1] = 0x00141e84;
			break;
		case 0x90010001:
			r[1] = indexed ? 0x00008400 : 0x00148400;
			break;
		case 0x90020205:
			r[1] = lane_status;
			r[2] = 0;
			break;
		case 0x90006000: r[1] = 0x00010000; break;
		case 0x90016000:
			r[1] = dsc_nack ? 0x10000000 : indexed ? 0 : 0x00010000;
			break;
		case 0x90011500: r[1] = 0x00020000; break;
		case 0x90001401: r[1] = 0x00307500; break;
		default: abort();
		}
	}
	return time += 50000;
}
static uint32_t power = 0x80000008, ddi = 0x8a000006;
static uint32_t conf = 0xc0000000, plane_flags;
static uint8_t nvs[3 * PAGE];

void *kheap_alloc(size_t bytes) { return malloc(bytes); }
bool kheap_free(void *ptr) { free(ptr); return true; }

bool acpi_nvs_read(const struct boot_info *info, uint64_t address,
	void *dest, size_t bytes)
{
	assert(info == &boot);
	if (address < 0x90000000 || address - 0x90000000 >= sizeof(nvs) ||
	    bytes > sizeof(nvs) - (address - 0x90000000))
		return false;
	memcpy(dest, nvs + (address - 0x90000000), bytes);
	return true;
}

static void make_vbt(uint8_t *p)
{
	memcpy(p, "$VBT", 4);
	p[22] = 48;
	p[24] = 108;
	p[28] = 48;
	memcpy(p + 48, "BIOS_DATA_BLOCK", 15);
	p[64] = 244;
	p[66] = 22;
	p[68] = 60;
	p[70] = 2;
	p[71] = 35;
	p[77] = 30;
	p[80] = 4;
	p[81] = 16;
	p[94] = 10;
	p[103] = 0x40;
	uint8_t sum = 0;
	for (unsigned i = 0; i < 108; i++)
		sum += p[i];
	p[26] -= sum;
}

static void test_firmware(void)
{
	struct i915_vbt vbt;
	memcpy(nvs, "IntelGraphicsMem", 16);
	nvs[16] = 8;
	nvs[23] = 3;
	nvs[88] = 4;
	nvs[0x3bb] = 0x20;
	nvs[0x3c2] = 108;
	make_vbt(nvs + 8192);
	i915_vbt_boot(&boot, &vbt);
	assert(vbt.version == 244 && vbt.edp_count == 1 &&
	    vbt.port == 10 && vbt.aux == 0x40);
	nvs[8192 + 26]++;
	i915_vbt_boot(&boot, &vbt);
	assert(!vbt.version);
	make_vbt(nvs + 0x400);
	i915_vbt_boot(&boot, &vbt);
	assert(vbt.version == 244 && vbt.edp_count == 1);
	/* Reject an oversized child even with a correct VBT checksum. */
	nvs[0x400 + 77]++;
	nvs[0x400 + 26]--;
	i915_vbt_boot(&boot, &vbt);
	assert(!vbt.version);
	nvs[8192 + 26]--;
}
static struct pci_device_info device;

size_t acpi_mcfg_regions(struct acpi_mcfg_region *out, size_t capacity)
{
	assert(capacity);
	*out = (struct acpi_mcfg_region){.base = ECAM_BASE};
	return 1;
}

uint64_t vmm_vmalloc_start(void) { return (uintptr_t)ecam - sizeof(ecam); }
uint64_t vmm_vmalloc_device_start(void) { return (uintptr_t)window; }
uint64_t vmm_vmalloc_device_end(void) { return (uintptr_t)window + sizeof(window); }
struct address_space *vmm_kernel_address_space(void) { return NULL; }

bool vmm_physical_range_mmio_safe(uint64_t pa, uint64_t size)
{
	return (pa >= GSM_BASE && pa < GSM_BASE + 0x800000 && size <= GSM_BASE + 0x800000 - pa) ||
	    (pa == ECAM_BASE && size == sizeof(ecam)) ||
	    (pa >= REG_BASE && pa < REG_BASE + (16U << 20) &&
	    size <= REG_BASE + (16U << 20) - pa);
}

bool vmm_map_page(struct address_space *space, uint64_t va, uint64_t pa,
	unsigned flags)
{
	(void)space;
	if (pa >= ECAM_BASE && pa < REG_BASE) {
		assert(va == (uintptr_t)ecam + (pa - ECAM_BASE));
		return true;
	}
	bool writable = (flags & VMM_WRITE) && pa != REG_BASE + 0x64000;
	if (writable && pa == REG_BASE + 0x22000) {
		assert(registration_mode() && (*wake_ack & *render_ack & 1));
	} else if (writable && pa == REG_BASE + 0x9000) {
		assert((mode == I915_GUC_RESET || pin_mode()));
	} else if (writable && pa == REG_BASE + 0xa000) {
		assert((mode == I915_WOPCM || (mode == I915_GUC_RESET || pin_mode())) && wake_ack);
		if (wake_case == MAP_FAIL)
			return false;
		wake_maps++;
	} else if (writable && ct_mode() && pa == REG_BASE + 0x190000) {
		assert(ct_case != CT_AUTH && clears && *guc_status == 0x8000f00a);
		for (unsigned i = (guc_pages - 6) * PAGE; !requests && i < guc_pages * PAGE; i++)
			assert(!test_ram[i]);
	} else if (writable && (pa == REG_BASE + 0x70000 || pa == REG_BASE + 0x190000 ||
	    pa == REG_BASE + 0x44000)) {
		assert((runtime || mode == I915_FLIP) && have_edid);
	} else if (writable && (pa == REG_BASE + 0xc000 || pa == REG_BASE + 0x138000)) {
		assert(load_mode());
	} else if (writable && pin_mode() && !runtime) {
		assert(pa >= GSM_BASE && pa < GSM_BASE + 0x800000);
		unsigned first = (pa - GSM_BASE) / 8;
		assert((first >= ARL_GUC_ALT_FIRST && first < ARL_GUC_ALT_END) ||
		    (first >= 0x12000 - 512 && first < 0x12000 + 4106) ||
		    (first >= 0xfc000 - 512 && first <= 0xfc000 + 512));
		if (fail_second && first == 0x12000 - 512)
			return false;
		write_maps++;
	} else if (writable) {
		assert(runtime || writable_gsm || ((mode == I915_BIND || mode == I915_FLIP) && have_edid));
		uint64_t left = GSM_BASE + 0x10000 * 8;
		uint64_t right = GSM_BASE + 0x13200 * 8;
		assert((pa >= left && pa < left + 13 * PAGE) ||
		    (pa >= right && pa < right + 13 * PAGE));
		for (unsigned j = 0; j < 64; j++)
			assert(pages[j] != pa);
		if (fail_second && pa == right)
			return false;
		write_maps++;
	}
	assert(flags == (pa == REG_BASE + 0x64000 || writable ?
	    (VMM_UNCACHED | VMM_WRITE) : VMM_UNCACHED));
	unsigned n = (va - (uintptr_t)window) / PAGE;
	assert(n < 64 && !pages[n]);
	written[n] = writable && pa < REG_BASE;
	pages[n] = pa;
	mapped++;
	uint32_t *r = (uint32_t *)(uintptr_t)va;
	memset(r, 0, PAGE);
	if (pa == REG_BASE) {
		r[0xd08 / 4] = presenting ? 0 : 63U << 16;
		r[0xd8c / 4] = (12U << 22) | (presenting ? (74U << 14) | 4 : (71U << 14) | 3);
		render_ack = &r[0xd84 / 4];
		*render_ack = wake_case == RENDER_BUSY ? 9 : 8;
		wake_ack = &r[0xdfc / 4];
		*wake_ack = wake_case == BUSY ? 5 : 4;
	} else if (pa == REG_BASE + 0xa000) {
		assert(writable);
		wake_req = &r[0x188 / 4];
		render_req = &r[0x278 / 4];
	} else if (pa == REG_BASE + 0x9000) {
		assert((mode == I915_WOPCM && !writable) || ((mode == I915_GUC_RESET || pin_mode()) && writable));
		gdrst = &r[0x41c / 4];
		*gdrst = wake_case == RESET_BUSY ? 8 : wake_case == RESET_DONE ? 1 :
		    wake_case == RESET_INVALID ? UINT32_MAX : 0;
	} else if (pa == REG_BASE + 0xc000) {
		assert(writable == (load_mode()) && (mode == I915_WOPCM || (mode == I915_GUC_RESET || pin_mode())));
		guc_status = r;
		r[0] = wake_case == BAD_READ ? UINT32_MAX : guc_initial;
		dma_ctrl = &r[0x314 / 4];
		*dma_ctrl = dma_initial;
		wake_ticks = 0;
		r[0x340 / 4] = wake_case == OVERFLOW ? 0xffffc001 : 0x40001;
		r[0x50 / 4] = wake_case == UNLOCKED ? 0x200000 :
		    wake_case == SMALL ? 0x7001 : 0x200001;
		r[0x68 / 4] = wake_case == PRIVILEGED ? 1U << 29 : 0;
	} else if (pa == REG_BASE + 0x190000) {
		if (runtime || mode == I915_FLIP)
			irq_tile = r;
		else
			tile = r;
	} else if (pa == REG_BASE + 0x22000) {
		assert(writable);
	} else if (pa == REG_BASE + 0x44000) {
		de = r;
		de[0x404 / 4] = UINT32_MAX;
	} else if (pa == REG_BASE + 0x64000) {
		aux_maps++;
		aux_regs = r + 4;
	} else if (pa == REG_BASE + 0x70000) {
		frame_counter = r + 0x40 / 4;
		frame_time = 0;
		r[2] = conf;
		r[0x180 / 4] = 0x84000000 | plane_flags;
		r[0x188 / 4] = FRAME_PITCH / 64;
		r[0x190 / 4] = (2079U << 16) | 3119;
		r[0x1ac / 4] = r[0x19c / 4] = boot_surface;
	} else if (pa == REG_BASE + 0xc7000) {
		r[0x200 / 4] = power;
	} else if (pa == REG_BASE + 0x60000) {
		r[0x1c / 4] = source;
		r[0x400 / 4] = ddi;
		r[0x800 / 4] = psr ? (1U << 31) : 0;
		r[0x900 / 4] = psr2 ? (1U << 31) : 0;
		r[0x420 / 4] = vrr ? (1U << 31) : 0;
		r[0] = (3399U << 16) | 3119;
		r[2] = (3335U << 16) | 3331;
		r[3] = ((slow ? 4415U : 2207U) << 16) | 2079;
		r[5] = ((slow ? 4410U : 2202U) << 16) | (slow ? 4409U : 2201U);
		r[0x40 / 4] = 900864;
		r[0x44 / 4] = zero_n ? 0 : (indexed ? 600000 : 540000);
	} else if (pa == REG_BASE + 0x68000) {
		r[0x180 / 4] = scalers[0];
		r[0x280 / 4] = scalers[1];
	} else if (pa == REG_BASE + 0x108000) {
		r[0x40 / 4] = 0x04c0;
		r[0x2c0 / 4] = 2U << 7;
		r[0xc0 / 4] = GSM_BASE + 0x800000;
		r[0x100 / 4] = GSM_BASE;
	} else if (pa == REG_BASE + 0x138000) {
		if (writable)
			pm = &r[0x16c / 4];
		r[0x914 / 4] = 1;
	} else {
		assert(pa >= GSM_BASE && pa < GSM_BASE + 0x800000);
		unsigned first = (pa - GSM_BASE) / 8;
		if ((mode == I915_MEMORY || (mode == I915_WOPCM || (mode == I915_GUC_RESET || pin_mode())) || mode == I915_BIND || mode == I915_FLIP) && (!first || scan_pages))
			scan_pages++;
		for (unsigned i = 0; i < PAGE / 8; i++) {
			unsigned index = first + i;
			uint64_t pte = initial_pte(index);
			if (guc_occupied && writable && index == 0x12000)
				pte = 2;
			unsigned start = boot_surface / PAGE;
			if (index >= start && index < start + FRAME_PAGES)
				pte = 0x800003ULL + (index - start) * PAGE;
			if (scan_pages && changed_entry && index == start)
				pte = 0;
			if (occupied && scan_pages > 2048 && index == 65536)
				pte = 2;
			if (fragmented && index >= 65536 && !(index % 4096))
				pte = 2;
			if (opaque_local && !writable && index == 65536)
				pte = 3; /* foreign local mapping below DSM */
			if (index == 8191)
				pte = 0x800003; /* alias */
			if (index == 8192)
				pte = 1; /* system memory */
			if (index == 8193)
				pte = 2; /* invalid but nonzero */
			if (index == (1U << 20) - 1)
				pte = invalid_local ? UINT64_MAX : 0x800003 + 10000 * PAGE;
			window[n * PAGE / 8 + i] = pte;
		}
	}
	return true;
}

bool vmm_unmap_page(struct address_space *space, uint64_t va, uint64_t *pa)
{
	(void)space;
	unsigned n = (va - (uintptr_t)window) / PAGE;
	assert(n < 64 && pages[n]);
	*pa = pages[n];
	if (written[n]) {
		for (unsigned j = 0; j < PAGE / 8; j++)
			assert(window[n * PAGE / 8 + j] ==
			    (((occupied && *pa == GSM_BASE + 0x80000) ||
			    (guc_occupied && *pa == GSM_BASE + 0x12000 * 8)) && !j ? 2U : initial_pte((*pa - GSM_BASE) / 8 + j)));
		written[n] = false;
	}
	if (*pa == REG_BASE + 0x22000)
		assert(((uint32_t *)(uintptr_t)va)[0x1d0 / 4] == 0x18000800);
	if (*pa == REG_BASE + 0x9000)
		gdrst = NULL;
	if (*pa == REG_BASE + 0x138000 && pm) {
		assert(*pm == starts);
		pm = NULL;
	}
	if (*pa == REG_BASE + 0xc000 && starts) {
		assert(clears == 1 && *dma_ctrl == (upload_case == DMA_TIMEOUT));
		dma_ctrl = guc_status = NULL;
	} else if (*pa == REG_BASE + 0xc000) {
		assert(*dma_ctrl == (finish_dma ? dma_initial & ~1U : dma_initial));
		dma_ctrl = guc_status = NULL;
	}
	if (*pa == REG_BASE + 0xa000) {
		assert(*wake_req == (wake_case == BUSY || wake_case == RENDER_BUSY ? 0U : 0x10000U));
		assert(*render_req == *wake_req && (*render_ack & 8));
		render_req = NULL;
		assert(*wake_ack & 4);
		wake_req = NULL;
	}
	if (*pa == REG_BASE)
		wake_ack = render_ack = NULL;
	if (*pa == REG_BASE + 0x190000) {
		if (runtime || mode == I915_FLIP)
			irq_tile = NULL;
		else
			tile = NULL;
	}
	if (*pa == REG_BASE + 0x44000)
		de = NULL;
	if (*pa == REG_BASE + 0x70000)
		frame_counter = NULL;
	if (*pa == REG_BASE + 0x64000) {
		assert(aux_regs[0] == 0);
		aux_regs = NULL;
	}
	pages[n] = 0;
	return true;
}

void klog(const char *msg) { (void)msg; }
void klog_u64(uint64_t n) { (void)n; }
_Noreturn void kernel_halt(void) { abort(); }

bool framebuffer_device_info(struct os_framebuffer_info *fb)
{
	*fb = (struct os_framebuffer_info){
		.width = 3120, .height = 2080, .pitch = FRAME_PITCH, .size = FRAME_PITCH * 2080,
		.bits_per_pixel = 32, .red_mask_size = 8, .green_mask_size = 8,
		.blue_mask_size = 8, .red_mask_shift = 16, .green_mask_shift = 8,
	};
	return true;
}

bool framebuffer_device_boot_physical(uint64_t *base, uint64_t *size)
{
	/* Actual GOP address observed on the 7d51 notebook. */
	*base = presenting ? 0x70800000ULL : 0x4000800000ULL;
	*size = FRAME_PITCH * 2080;
	return true;
}

static bool found(const struct pci_device_info *d, void *ctx)
{
	(void)ctx;
	assert(i915_matches(d));
	device = *d;
	return true;
}

static void probe(bool accepted)
{
	mapped = published = scan_pages = write_maps = 0;
	assert(!mprotect(ecam, sizeof(ecam), PROT_READ));
	i915_boot_probe(&device, mode, &boot);
	assert(i915_boot_snapshot()->vbt.edp_count == (accepted && nvs[0] ? 1 : 0));
	assert(!mprotect(ecam, sizeof(ecam), PROT_READ | PROT_WRITE));
	assert((mapped != 0) == accepted && !allocations && !pins);
	assert(i915_boot_snapshot()->verified_pages ==
	    (accepted && !changed_entry && !invalid_local ? FRAME_PAGES : 0));
	for (unsigned i = 0; i < 64; i++)
		assert(!pages[i]);
	struct pci_device_lease lease;
	assert(pci_device_claim(&device, &lease));
	assert(pci_device_release(&lease));
}

static void test_msi(uint32_t *cfg)
{
	struct pci_device_lease lease;
	struct pci_bar_resource bar;
	assert(pci_device_claim(&device, &lease));
	cfg[1] |= 1U << 20;
	cfg[0x34 / 4] = 0x50;
	uint32_t *cap = cfg + 0x50 / 4;
	cap[0] = 5;
	assert(!pci_arl_p_msi_enable(&lease, 0));
	assert(pci_arl_p_display_bar(&lease, &bar));
	assert(!pci_arl_p_msi_enable(&lease, 255));
	cap[0] = 0x5005;
	assert(!pci_arl_p_msi_enable(&lease, 0));
	cap[0] = 0x5405;
	assert(!pci_arl_p_msi_enable(&lease, 0));
	cap[0] = 0x10005;
	assert(!pci_arl_p_msi_enable(&lease, 0));
	for (unsigned wide = 0; wide < 2; wide++) {
		cap[0] = 5 | (wide << 23);
		cap[1] = 0x1000;
		cap[2] = 0xaaff0011;
		cap[3] = 0x12340055;
		assert(pci_arl_p_msi_enable(&lease, 3));
		assert(!pci_device_release(&lease) && !pci_arl_p_msi_enable(&lease, 0));
		assert(cap[1] == 0xfee03000 && cap[0] == (0x10005 | (wide << 23)));
		assert(!wide || !cap[2]);
		assert((cap[2 + wide] & 65535) == PCI_ARL_DISPLAY_VECTOR);
		assert(pci_arl_p_msi_disable(&lease));
		assert(cap[1] == 0x1000 && cap[2] == 0xaaff0011 && cap[3] == 0x12340055);
	}
	assert(pci_device_release(&lease));
	assert(!pci_arl_p_msi_enable(&lease, 0));
	memset(cap, 0, 16);
	cfg[1] = 6;
	cfg[0x34 / 4] = 0;
}

static void test_gsm_window(void)
{
	struct limine_memmap_entry e = {.base=GSM_BASE, .length=0x800000,
	    .type=LIMINE_MEMMAP_RESERVED};
	struct limine_memmap_entry *entry = &e;
	struct limine_memmap_response map = {.entry_count=1, .entries=&entry};
	struct boot_info info = {.memmap=&map};
	struct pci_device_lease lease;
	struct pci_bar_resource bar;
	struct pci_mmio_lease mm;
	assert(pci_device_claim(&device, &lease));
	assert(!pci_arl_p_display_current(&lease));
	assert(pci_arl_p_display_bar(&lease, &bar));
	assert(pci_arl_p_display_current(&lease));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 65537, 512, &mm));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 65536, 8195, &mm));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 0x11c00, 513, &mm));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 0x13000, 512, &mm));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 0xfc000, 512, &mm));
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, ARL_GUC_ALT_END - 17, 18, &mm));
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, ARL_GUC_ALT_SPLIT - 277, 287, &mm));
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, 0xfc000, 512, &mm));
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, 0xfbfff, 515, &mm));
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, 0x12000 - 277, 4384, &mm));
	e.type = LIMINE_MEMMAP_USABLE;
	assert(!pci_arl_p_guc_window(&lease, &bar, &info, GSM_BASE, 0xfbfff, 514, &mm));
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 65536, 512, &mm));
	e.type = LIMINE_MEMMAP_RESERVED;
	e.length--;
	assert(!pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 65536, 512, &mm));
	e.length++;
	writable_gsm = true;
	assert(pci_arl_p_gsm_window(&lease, &bar, &info, GSM_BASE, 65536, 512, &mm));
	assert(!pci_device_release(&lease));
	assert(pci_mmio_release(&mm));
	assert(pci_device_release(&lease));
	assert(!pci_arl_p_display_current(&lease));
	writable_gsm = false;
}

static void test_persistent_flip(void)
{
	mode = I915_FLIP;
	probe(true);
	const struct i915_snapshot *s = i915_boot_snapshot();
	assert(s->memory.flip_gsm == GSM_BASE && !write_maps);
	fail_second = true;
	assert(!i915_flip_attach(&device, &boot));
	assert(!pins && !allocations && !frame_counter);
	fail_second = false;
	occupied = true;
	assert(!i915_flip_attach(&device, &boot));
	assert(!pins && !allocations && !frame_counter);
	occupied = false;
	assert(i915_flip_attach(&device, &boot));
	struct i915_flip_stats stats;
	assert(i915_flip_stats(&stats) && !stats.presented && !stats.active && !stats.bcs);
	assert(!i915_frame_attach(&device) && pins == 2 * FRAME_PAGES && allocations == 2);
	volatile uint32_t *pipe = frame_counter - 0x40 / 4;
	assert(pipe[0x19c / 4] == s->surface && pipe[0x1ac / 4] == s->surface);
	struct shm_object *src = calloc(1, sizeof(*src) + FRAME_PAGES * sizeof(uint64_t));
	assert(src);
	src->page_count = FRAME_PAGES;
	for (unsigned i = 0; i < FRAME_PAGES; i++)
		src->pages[i] = 0x100000000ULL + (2 * FRAME_PAGES + i) * PAGE;
	struct os_framebuffer_present damage = {
		.pitch = 3120 * 4, .count = 1, .damage = {{0, 0, 1, 1}}
	};
	uint32_t sequence;
	for (unsigned i = 0; i < 3; i++) {
		if (i == 2)
			frame_time += 8333333;
		test_ram[2 * FRAME_PAGES * PAGE] = 42 + i;
		assert(!i915_flip_present(src, &damage));
		assert(i915_frame_counter(&sequence));
		assert(pipe[0x1ac / 4] == s->memory.candidate[i % 2] * PAGE);
		assert(test_ram[(i % 2) * FRAME_PAGES * PAGE] == 42 + i);
	}
	assert(i915_flip_leave(NULL) && pipe[0x1ac / 4] == s->surface);
	uint64_t timestamp = 0;
	uint32_t latched, current;
	assert(!i915_page_flip(src, damage.pitch, &latched, &timestamp));
	assert(timestamp && i915_frame_counter(&current) && current == latched);
	assert(i915_flip_stats(&stats) && stats.active && !stats.disabled);
	assert(stats.one_period == 1 && stats.two_periods == 1 && !stats.other_gaps);
	assert(stats.presented == 4 && stats.page_flips == 1 && stats.last_sequence == latched);
	assert(i915_flip_leave(src));
	assert(i915_flip_stats(&stats) && !stats.active && !stats.failures &&
	    stats.last_sequence == latched);
	assert(pipe[0x19c / 4] == s->surface && pipe[0x1ac / 4] == s->surface);
	assert(pins == 2 * FRAME_PAGES && allocations == 2);
	free(src);
	uint32_t *cfg = ecam + (2U << 15) / 4;
	cfg[1] |= 1U << 20;
	cfg[0x34 / 4] = 0x50;
	cfg[0x50 / 4] = 0x800005;
	bool enabled;
	assert(i915_vblank_attach() == !timeout_irq);
	uint64_t n = i915_vblank_count(&enabled);
	if (timeout_irq) {
		assert(!enabled && !n && !irq_tile && !de && cfg[0x50 / 4] == 0x800005);
		struct interrupt_frame late = {0};
		assert(handler(&late) == &late && eois == 1);
	} else {
		assert(enabled && n >= 2 && n == eois && n == vblanks);
		assert(!irq_tile[4] && !de[0x408 / 4]);
		if (silent_irq) {
			timeout_irq = true;
			for (unsigned i = 0; i < 2100; i++)
				(void)timer_monotonic_ns();
			i915_vblank_watchdog();
		} else {
			inject_irq(2);
		}
		assert(i915_vblank_count(&enabled) == n && !enabled && eois == n + !silent_irq);
		assert(!(irq_tile[2] & 0x80000000) && !de[0x40c / 4]);
		assert(de[0x404 / 4] == UINT32_MAX && de[0x408 / 4] == (silent_irq ? 0U : 2U));
	}
	assert(losses == 1);
	assert(i915_frame_counter(&sequence));
}

static uint64_t guc_entry(unsigned index)
{
	for (unsigned i = 0; i < 64; i++)
		if (written[i] && pages[i] == GSM_BASE + (index / 512) * PAGE)
			return window[i * 512 + index % 512];
	abort();
}

/* Follow only addresses encoded by the driver. This host-side decoder
 * runs after probing and never advances the shared CT or engine tails. */
static void *model_page(uint64_t pa)
{
	assert(!(pa & (PAGE - 1)) && pa >= 0x100000000ULL);
	uint64_t offset = pa - 0x100000000ULL;
	assert((runtime ? offset < sizeof(test_ram) : offset / PAGE < guc_pages) && offset < sizeof(test_ram));
	return test_ram + offset;
}

static uint32_t *model_ggtt(uint32_t address)
{
	assert(!(address & (PAGE - 1)));
	uint64_t pte = guc_entry(address / PAGE);
	assert((pte >> 52) == 2 && (pte & 4095) == 1);
	return model_page(pte & ~((2ULL << 52) | 1));
}

static uint32_t *model_ppgtt(uint64_t root, uint32_t address, bool writable)
{
	assert(!(address & 4095));
	for (int shift = 39; shift >= 12; shift -= 9) {
		uint64_t entry;
		unsigned slot = ((uint64_t)address >> shift) & 511;
		memcpy(&entry, (uint8_t *)model_page(root) + slot * 8, 8);
		assert((entry & 4095) == (shift != 12 ? 0x1b : writable ? 0x13 : 0x11));
		root = entry & ~4095ULL;
	}
	return model_page(root);
}

/* Decode the live LRC tail and XY_SRC_COPY_BLT through the modeled page
 * tables. Apply only the rectangle expressed by the hardware packet. */
static void model_update(unsigned slot)
{
	const uint32_t *regs = model_ggtt(ct_base - 5 * PAGE);
	assert(slot && slot <= 2 && regs[7] == 88 + 96 * slot);
	const uint32_t *ring = model_ggtt(regs[9]) + 24 * slot;
	assert(ring[5] == 0x18800101 && ring[6] == 0x200000 + 64 * slot && !ring[7]);
	uint64_t root = ((uint64_t)regs[49] << 32) | regs[51];
	const uint32_t *cmd = model_ppgtt(root, ring[6] & ~4095U, false) + (ring[6] % PAGE) / 4;
	assert(cmd[0] == 0x50800008 && cmd[1] == 0x3000100 && cmd[7] == 256);
	assert(cmd[2] == cmd[6] && cmd[2] == (slot == 1 ? 0x20007U : 0x60019U));
	assert(cmd[3] == (slot == 1 ? 0xb0026U : 0x100040U) && cmd[10] == 0x5000000);
	const uint32_t *src = model_ppgtt(root, cmd[8], false);
	uint32_t *dst = model_ppgtt(root, cmd[4], true);
	for (unsigned i = 0; i < 1024; i++)
		assert(src[i] == (0x7d510000U | (slot << 12) | i));
	unsigned x = cmd[2] & 65535, width = (cmd[3] & 65535) - x;
	for (unsigned y = cmd[2] >> 16; y < (cmd[3] >> 16); y++)
		memcpy(dst + 64*y + x, src + 64*y + x, width * 4);
	assert(ring[16] == 0x13004002 && ring[17] == ct_base - PAGE + 4 && ring[19] == slot + 1);
	uint32_t *status = model_ggtt(ring[17] & ~4U);
	assert(*status == slot);
	if (damage == DAMAGE_OUTSIDE)
		dst[0] ^= 1;
	if (damage == DAMAGE_OVERLAP && slot == 2)
		dst[6 * 64 + 25] ^= 0x3000;
	if (damage != DAMAGE_TIMEOUT)
		*status = damage == DAMAGE_SEQNO ? 77 : ring[19];
}

static void test_pinned_copy(void)
{
	const uint32_t *registration = model_ggtt(ct_base + PAGE) + 3;
	assert((registration[11] & 4095) == 0x11d && !registration[12]);
	uint32_t lrc = registration[11] & ~4095U;
	const uint32_t *regs = model_ggtt(lrc + PAGE);
	uint64_t root = ((uint64_t)regs[49] << 32) | regs[51];
	assert(!regs[5] && regs[7] == 88 && regs[11] == 1);
	const uint32_t *wa = model_ggtt(regs[19] & ~4095U);
	if (presenting) {
		assert(wa[0] == 0x5000000);
	} else {
		assert(wa[0] == 0x5100000e && wa[4] == 0x3ff000 && wa[16] == 0x5000000);
		assert(model_ppgtt(root, wa[4], true) != model_ppgtt(root, 0x8000000, true));
	}
	const uint32_t *ring = model_ggtt(regs[9]);
	assert(ring[5] == 0x18800101 && !ring[7]);
	const uint32_t *cmd = model_ppgtt(root, ring[6], false);
	assert(cmd[0] == 0x50800008 && cmd[1] == 0x03000100 && !cmd[2]);
	assert(cmd[3] == 0x00100040 && !cmd[5] && !cmd[6] && cmd[7] == 256);
	assert(!cmd[9] && cmd[10] == 0x05000000 && !cmd[11]);
	const uint32_t *src = model_ppgtt(root, cmd[8], false);
	uint32_t *dst = model_ppgtt(root, cmd[4], true);
	assert(src != dst && dst != cmd);
	for (unsigned i = 0; i < PAGE / 4; i++)
		assert(src[i] == (0x7d510000U | i) && !dst[i]);
	for (unsigned y = 0; y < (cmd[3] >> 16); y++)
		memcpy((uint8_t *)dst + y * (cmd[1] & 65535),
		    (const uint8_t *)src + y * cmd[7], (cmd[3] & 65535) * 4);
	assert(!memcmp(src, dst, PAGE));
	if (copy_case) {
		assert(ring[16] == 0x13004002 && (ring[17] & 4095) == 4 && !ring[18] && ring[19] == 1);
		uint32_t *status = model_ggtt(ring[17] & ~4U);
		assert(!status[0]);
		if (copy_case == COPY_CORRUPT)
			dst[1023] ^= 1;
		if (copy_case != COPY_TIMEOUT)
			status[0] = copy_case == COPY_SEQNO ? 2 : ring[19];
	}
}

static unsigned frame_jobs;
static bool hang_frame;
static unsigned session_jobs;
enum { RESTART_AT = 2048, LAST_JOB = 3000 };
static void model_frame(void)
{
	const uint32_t *regs = model_ggtt(ct_base - 5 * PAGE);
	uint64_t root = ((uint64_t)regs[49] << 32) | regs[51];
	const uint32_t *ring = model_ggtt(regs[9]);
	unsigned slot = session_jobs % 32;
	assert(regs[7] == 88 + 128 * slot);
	ring += slot * 32;
	assert(ring[19] == frame_jobs + 1 && ring[6] == 0x200000);
	for (unsigned i = 24; i < 32; i++)
		assert(!ring[i]);
	const uint32_t *cmd = model_ppgtt(root, ring[6], false);
	unsigned target = frame_jobs % 2;
	assert(frame_counter[ (0x1ac - 0x40) / 4 ] !=
	    i915_boot_snapshot()->memory.candidate[target] * PAGE);
	for (unsigned n = 0; ; n++, cmd += 10) {
		if (*cmd == 0x05000000) {
			assert(n == (frame_jobs == 3 ? 2 : 1));
			break;
		}
		if (frame_jobs == 3 && !n) {
			/* Move x=2 from the live first plane to x=3 in the second.
			 * The following ordinary copy replays the prior damage. */
			assert(cmd[0] == 0x50800008 && cmd[1] == (0x3000000 | FRAME_PITCH));
			assert(cmd[2] == 3 && cmd[3] == 0x10004 && cmd[6] == 2);
			assert(cmd[4] == 0xc000000 && cmd[8] == 0x8000000 && cmd[7] == FRAME_PITCH);
			uint32_t *dst = model_ppgtt(root, cmd[4], true);
			const uint32_t *front = model_ppgtt(root, cmd[8], true);
			dst[3] = front[2];
			continue;
		}
		if (!frame_jobs) {
			assert(!n && cmd[0] == 0x5110000e && cmd[1] == (0x02400000 | (FRAME_PITCH - 1)));
			assert(!cmd[2] && cmd[3] == (2080U << 16 | 3120));
			assert(cmd[4] == 0x8000000 && !cmd[5] && cmd[6] == 0x80000000);
			assert(cmd[7] == 0xff123456 && cmd[16] == 0x05000000);
			for (unsigned off = 0; off < FRAME_PITCH * 2080; off += PAGE) {
				uint32_t *dst = (void *)model_ppgtt(root, cmd[4] + off, true);
				for (unsigned j = 0; j < PAGE && off + j < FRAME_PITCH * 2080; j += 4)
					dst[j / 4] = cmd[7];
			}
			break;
		}
		if (session_jobs < 2)
			assert(!cmd[2] && cmd[3] == (2080U << 16 | 3120));
		else if (frame_jobs == 3)
			assert(n == 1 && cmd[2] == 2 && cmd[3] == 0x10003);
		else
			assert(cmd[2] == frame_jobs - 1 && cmd[3] == (1U << 16 | (frame_jobs + 1)));
		assert(n == (frame_jobs == 3) && cmd[0] == 0x50800008 && cmd[1] == (0x3000000 | FRAME_PITCH));
		assert(cmd[4] == (target ? 0xc000000U : 0x8000000U));
		assert(cmd[7] == FRAME_PITCH && cmd[8] == 0x4000000 && cmd[2] == cmd[6]);
		unsigned x = cmd[2] & 65535, right = cmd[3] & 65535;
		assert(x < right && right <= 3120 && (cmd[3] >> 16) <= 2080);
		for (unsigned y = cmd[2] >> 16; y < (cmd[3] >> 16); y++) {
			unsigned offset = y * FRAME_PITCH + x * 4, left = (right - x) * 4;
			while (left) {
				unsigned page = offset & ~4095U, in = offset % PAGE;
				unsigned bytes = left < PAGE - in ? left : PAGE - in;
				uint8_t *src = (void *)model_ppgtt(root, cmd[8] + page, false);
				uint8_t *dst = (void *)model_ppgtt(root, cmd[4] + page, true);
				assert(src == test_ram + (reject_import ? 3 : 5) * FRAME_PAGES * PAGE + page);
				assert(dst == test_ram + (1 + target) * FRAME_PAGES * PAGE + page);
				memcpy(dst + in, src + in, bytes);
				offset += bytes;
				left -= bytes;
			}
		}
	}
	uint32_t *done = model_ggtt(ring[17] & ~4U);
	assert(*done == (session_jobs ? frame_jobs : 0));
	session_jobs++;
	if (session_jobs == 33) {
		/* First reuse of slot zero. GuC retires the request before
		 * the GPU publishes its breadcrumb. */
		pending_completion = done;
		pending_value = ring[19];
		completion_delay = 3;
	} else if (!hang_frame) {
		*done = ring[19];
	}
	frame_jobs++;
}

static uint32_t *model_g2h(unsigned cursor)
{
	unsigned word = cursor % 4096;
	return model_ggtt(ct_base + (2 + word / 1024) * PAGE) + word % 1024;
}

static void model_present_ct(void)
{
	uint32_t *tx = ct_page(0), *rx = tx + 512, *send = ct_page(1);
	static unsigned phase;
	unsigned pos = tx[0], event = rx[0];
	if (phase == 2 && send[(pos + 1) % 1024] == 0x20001000) {
		assert(tx[1] == (pos + 3) % 1024 && (send[pos] & 255) == 2);
		assert(send[(pos + 2) % 1024] == 1 && rx[1] == event);
		tx[0] = tx[1];
		model_frame();
		if (session_jobs > 1) {
			*model_g2h(event) = 1;
			*model_g2h(event + 1) = 0x90008003;
			rx[1] = (event + 2) % 4096;
		}
		return;
	}
	unsigned words = phase == 0 ? 13 : phase == 3 ? 3 : 4;
	assert(tx[1] == (pos + words) % 1024 && rx[1] == event);
	assert((send[pos] & 255) == words - 1);
	unsigned op = send[(pos + 1) % 1024];
	assert(op == (phase == 0 ? 0x20004502U : phase == 3 ? 0x20004503U : 0x20001001U));
	tx[0] = tx[1];
	if (!phase) {
		assert(!frame_jobs || frame_jobs == RESTART_AT);
		session_jobs = 0;
		assert(send[(pos + 11) % 1024] == ((ct_base - 6 * PAGE) | 0x11d));
	} else {
		assert(send[(pos + 2) % 1024] == 1);
		if (phase != 3) {
			assert(send[(pos + 3) % 1024] == (phase == 1));
			if (phase == 1)
				model_frame();
		}
		if (phase == 3 && close_timeout)
			return;
		/* Queue a log notification and the enable reply together.
		 * The final frame still tests the original breadcrumb timeout. */
		if (phase == 1 && frame_jobs == RESTART_AT + 1) {
			*model_g2h(event) = 1;
			*model_g2h(event + 1) = 0x90008003;
			event += 2;
		}
		*model_g2h(event) = phase == 3 ? 2 : 3;
		*model_g2h(event + 1) = phase == 3 ? 0x90004600 : 0x90001002;
		*model_g2h(event + 2) = 1;
		if (phase != 3)
			*model_g2h(event + 3) = phase == 1;
		event += phase == 3 ? 3 : 4;
		if (phase == 1 && (frame_reset || frame_short)) {
			*model_g2h(event) = 2;
			*model_g2h(event + 1) = 0x90001008;
			*model_g2h(event + 2) = 1;
			event += frame_short ? 2 : 3;
		}
		rx[1] = event % 4096;
	}
	phase = (phase + 1) % 4;
}

static void test_present_frames(void)
{
	runtime = true;
	assert(i915_flip_attach(&device, &boot));
	assert(guc_entry(65536) == initial_pte(65536));
	assert(guc_entry(ARL_GUC_END_PAGE) == initial_pte(ARL_GUC_END_PAGE));
	assert(i915_bcs_present_active());
	if (frame_msi) {
		assert(!mprotect(ecam, sizeof(ecam), PROT_READ | PROT_WRITE));
		uint32_t *cfg = ecam + (2U << 15) / 4;
		cfg[1] |= 1U << 20;
		cfg[0x34 / 4] = 0x50;
		cfg[0x50 / 4] = 0x800005;
		assert(i915_vblank_attach());
		assert(irq_tile && tile && irq_tile != tile);
		assert(!mprotect(ecam, sizeof(ecam), PROT_READ));
	}
	struct shm_object *src = calloc(1, sizeof(*src) + FRAME_PAGES * sizeof(uint64_t));
	assert(src);
	src->page_count = FRAME_PAGES;
	src->references = 1;
	src->writable = true;
	for (unsigned i = 0; i < FRAME_PAGES; i++)
		src->pages[i] = 0x100000000ULL + (5 * FRAME_PAGES + i) * PAGE;
	uint32_t *pixels = (void *)(test_ram + 5 * FRAME_PAGES * PAGE);
	for (unsigned j = 0; j < 3120 * 2080; j++)
		pixels[j] = 0xff123456;
	struct os_framebuffer_present damage = {.pitch = 12480, .count = 1, .damage = {{0, 0, 1, 1}}};
	*guc_status = frame_auth_loss ? 0x4000f00a : 0x8000500a;
	if (frame_auth_loss || frame_stall) {
		assert(i915_flip_present(src, &damage) == -EAGAIN);
		struct i915_flip_stats stats;
		assert(i915_flip_stats(&stats) && stats.disabled && stats.failures == 1);
		assert(!frame_jobs && !stats.bcs_completed && !stats.presented);
		assert(!stats.guc.reset && !stats.guc.dma && stats.guc.status == *guc_status);
		assert(frame_auth_loss ? stats.guc.polls == 1 : stats.guc.polls == 40);
		assert(!strcmp(stats.copy_error, frame_auth_loss ?
		    "GuC authentication lost before frame" : "GuC ready timeout before frame"));
		assert(!(*wake_ack & 1) && !(*render_ack & 1));
		free(src);
		return;
	}
	if (frame_reset || frame_short) {
		assert(i915_flip_present(src, &damage) == -EAGAIN);
		struct i915_flip_stats stats;
		assert(i915_flip_stats(&stats) && stats.disabled && !stats.presented);
		assert(!strcmp(stats.copy_error, frame_short ?
		    "invalid context message length or format" : "GuC context reset"));
		assert(stats.guc.header == 2 && stats.guc.hxg == 0x90001008);
		assert(stats.guc.data == (frame_short ? 0U : 1U));
		assert(!strcmp(stats.guc.phase, "enable") && ct_page(0)[512] == 13);
		assert(!(*wake_ack & 1) && !(*render_ack & 1));
		free(src);
		return;
	}
	if (close_timeout) {
		assert(!i915_flip_present(src, &damage));
		assert(i915_flip_leave(src));
		struct i915_flip_stats end;
		assert(i915_flip_stats(&end) && end.disabled && !end.active && end.failures == 1);
		assert(end.registrations == 1 && !end.retirements);
		assert(!strcmp(end.copy_error, "deregistration timeout"));
		assert(src->references == 2 && allocations == 6);
		assert(i915_flip_present(src, &damage) == -ENODEV);
		assert(!(*wake_ack & 1) && !(*render_ack & 1));
		free(src);
		return;
	}
	/* Cross both CT rings and the engine ring, then restart Weston. The final job writes the inactive buffer but
	 * withholds its breadcrumb, forcing a full firmware repaint. */
	for (unsigned i = 0; i <= LAST_JOB; i++) {
		if (i == RESTART_AT) {
			assert(i915_flip_leave(src));
			struct i915_flip_stats end;
			assert(i915_flip_stats(&end) && !end.active && !end.disabled);
			assert(end.registrations == 1 && end.retirements == 1 && end.updates == i - 1);
			assert(src->references == 1 && allocations == 5);
			assert(pins == guc_pages + 3 * FRAME_PAGES + 45);
			reject_import = !frame_msi;
		}
		damage.damage[0].x = i;
		if (i)
			pixels[i] = 0x12340000 + i;
		hang_frame = i == LAST_JOB;
		int result;
		if (!i) {
			struct os_drm_compose plan = {.fills = 1, .count = 1,
			    .color = 0xff123456, .boxes = {{0, 0, 3120, 2080}}};
			pixels[0] = 0;
			result = i915_compose(src, &damage, &plan);
			pixels[0] = plan.color;
		} else if (i == 3) {
			struct os_drm_compose move = {.moves = 1, .count = 3, .dx = 1,
			    .boxes = {{3, 0, 4, 2080}, {0, 0, 3, 2080}, {4, 0, 3120, 2080}}};
			pixels[3] = pixels[2];
			result = i915_compose(src, &damage, &move);
		} else if (i & 1) {
			struct os_drm_compose sync = {0};
			result = i915_compose(src, &damage, &sync);
		} else
			result = i915_flip_present(src, &damage);
		assert(result == (hang_frame ? -EAGAIN : 0));
		assert(frame_jobs == i + 1);
		struct i915_flip_stats stats;
		assert(i915_flip_stats(&stats) && stats.bcs && !!stats.copy_error == hang_frame);
		assert(stats.one_period + stats.two_periods + stats.other_gaps ==
		    i - (i >= RESTART_AT) - hang_frame);
		assert(stats.sampled >= stats.one_period + stats.two_periods);
		if (i == 100) {
			assert(stats.sampled == 100 && stats.outside_ns && stats.guard_ns);
			assert(stats.stage_ns && stats.submit_ns && stats.latch_ns);
			assert(stats.overlap_ns && stats.wait_ns);
			assert(i915_bcs_finish_frame(&stats)); /* No second retirement. */
		}
		assert(stats.direct_fills == 1 && stats.fill_rects == 1 && stats.fill_pixels == 3120 * 2080);
		uint64_t full = (uint64_t)FRAME_PITCH * 2080;
		uint64_t reads = i ? full + 8ULL * ((i < RESTART_AT ? i : RESTART_AT - 1) - 1) : 0;
		if (!reject_import && i >= RESTART_AT)
			reads += full + (i > RESTART_AT ? full + 8ULL * (i - RESTART_AT - 1) : 0);
		assert(stats.move_pixels == (i >= 3));
		assert(stats.direct_bytes == reads - 4 * stats.move_pixels);
		assert(stats.staging_seeds == reject_import);
		assert(stats.upload_bytes == (reject_import ? full + (i - RESTART_AT) * 4 : 0));
		assert(src->references == (reject_import ? 1 : 2));
		if (frame_msi) {
			bool enabled;
			uint64_t count = i915_vblank_count(&enabled);
			assert(count == vblanks && count == eois);
			assert(enabled == (i <= 2500));
			if (i == 2500) {
				assert(count >= i + 2 && !losses);
				timeout_irq = true;
				for (unsigned j = 0; j < 2200; j++)
					(void)timer_monotonic_ns();
				i915_vblank_watchdog();
				assert(losses == 1 && !strcmp(i915_vblank_status(), "delivery lost"));
			}
		}
		assert(stats.guc.notices == (i != 0) && !pending_completion);
		assert(stats.registrations == 1 + (unsigned)(i >= RESTART_AT));
		assert(stats.retirements == (i >= RESTART_AT));
		assert(stats.updates + stats.registrations == stats.bcs_completed);
		assert(stats.wraps == (i - hang_frame) / 32 - (i >= RESTART_AT));
		assert(stats.guc.status == 0x8000f00a && (i ? stats.guc.polls == 1 : stats.guc.polls > 1));
		if (hang_frame)
			assert(!strcmp(stats.copy_error, "copy timeout"));
		assert(stats.disabled == hang_frame && stats.failures == hang_frame);
		assert(stats.bcs_completed == i + 1 - hang_frame && stats.presented == stats.bcs_completed);
		const void *front = test_ram + (1 + i % 2) * FRAME_PAGES * PAGE;
		assert(!memcmp(front, pixels, (i + 1) * 4));
		if (i < 3)
			assert(!memcmp(front, pixels, FRAME_PITCH * 2080));
	}
	assert(!i915_bcs_present_active() && i915_flip_present(src, &damage) == -ENODEV);
	assert(frame_counter[(0x1ac - 0x40) / 4] == i915_boot_snapshot()->surface);
	assert(allocations == (reject_import ? 5 : 6));
	assert(pins == guc_pages + 3 * FRAME_PAGES + 45 + (reject_import ? 0 : FRAME_PAGES + 45));
	free(src);
}

static void test_guc_resident(unsigned fw)
{
	const struct i915_guc_info *g = &i915_boot_snapshot()->guc;
	mode = upload_case == PIN_ONLY ? I915_GUC_PIN : I915_GUC_LOAD;
	if (ct_case) {
		mode = presenting ? I915_BCS_PRESENT : damage ? I915_BCS_DAMAGE : copy_case ? I915_BCS_COPY : reg_case ? I915_BCS_REGISTER : bcs_trial ? I915_BCS_PIN : I915_GUC_CT;
		if (bcs_trial) {
			memset(test_ram + guc_pages * PAGE, 0xff, 16 * PAGE);
			guc_pages += 16;
		}
		ct_base = 0x12000000 + (guc_pages - fw - 276) * PAGE;
		memset(test_ram + guc_pages * PAGE, 0xff, 6 * PAGE);
		guc_pages += 6;
	}
	guc_initial = dma_initial = reset_commands = 0;
	reset_reply = RESET_ACK;
	if (presenting) {
		/* Match the notebook's modified BDB and verify that the
		 * route cannot be used for AUX or with a different DDI. */
		memcpy(nvs + 8192, "$VBT METEORLAKE", 15);
		nvs[8192 + 64] = 5;
		nvs[8192 + 65] = 1;
		mode = I915_AUX;
		probe(true);
		assert(i915_boot_snapshot()->vbt.checksum_bad && !aux_maps && !published);
		mode = I915_BCS_PRESENT;
		ddi = 0x92000006;
		probe(true);
		assert(!reset_commands && !starts && !write_maps && !published);
		ddi = 0x8a000006;
		static struct limine_file panel;
		panel.address = boot.framebuffer->edid;
		panel.size = boot.framebuffer->edid_size;
		boot.i915_edid = &panel;
		boot.framebuffer = NULL;
		nvs[0] = 0;
		mode = I915_AUX;
		probe(true);
		assert(!aux_maps && !published && !i915_boot_snapshot()->link.lanes);
		mode = I915_BCS_PRESENT;
		ddi = 0x92000006;
		probe(true);
		assert(!reset_commands && !starts && !write_maps && !published);
		ddi = 0x8a000006;
		boot_surface = 0xfe600000;
		dirty_gsm = true;
		assert(boot_surface + (uint64_t)FRAME_PAGES * PAGE > 0xfee00000);
		plane_flags = 1U << 9;
		probe(true);
		assert(!reset_commands && !starts && !write_maps && !g->retained);
		assert(i915_boot_snapshot()->panel.from_module);
		assert(strstr(i915_boot_snapshot()->status, "async flip"));
		plane_flags = 0;
		psr = true;
		probe(true);
		assert(!reset_commands && !starts && !write_maps && !g->retained);
		assert(g->status && strstr(g->status, "panel cadence unverified"));
		psr = false;
		struct limine_memmap_entry *ram = boot.memmap->entries[0];
		uint64_t low = ram->base;
		ram->base = 64ULL << 30;
		probe(true);
		assert(!i915_boot_snapshot()->memory.uninitialized_windows);
		assert(!reset_commands && !write_maps);
		ram->base = low;
		/* One PTE short after each foreign mapping, then an exact fit
		 * starting one entry into a GSM page. */
		spacing = FRAME_PAGES + 2;
		probe(true);
		assert(i915_boot_snapshot()->memory.guarded_runs == 1);
		assert(!reset_commands && !write_maps && !g->retained);
		spacing++;
		firmware_mapping = true;
		probe(true);
		assert(i915_boot_snapshot()->memory.uninitialized_windows);
		assert(i915_boot_snapshot()->memory.candidate[0] == 65538);
		assert(i915_boot_snapshot()->memory.cursor_guard == 65537 + FRAME_PAGES + 2);
		assert(i915_boot_snapshot()->memory.candidate[1] == ARL_GUC_END_PAGE + 2);
		assert(!reset_commands && !g->retained && !write_maps && !strcmp(g->status, "no guarded GuC data range"));
		firmware_mapping = false;
		/* Consecutive cleared entries still block the nonzero fallback. */
		zero_run = 2;
		probe(true);
		assert(i915_boot_snapshot()->memory.largest_zero_run == 2);
		assert(g->status && strstr(g->status, "missing GGTT scanout pair"));
		assert(!i915_boot_snapshot()->memory.uninitialized_windows);
		assert(!reset_commands && !write_maps);
		/* Isolated zeros in the plane, both GuC ranges and unrelated
		 * space must survive the entire registration and flip trial. */
		zero_run = 1;
		firmware_mapping = true;
		probe(true);
		assert(i915_boot_snapshot()->memory.largest_zero_run == 1);
		assert(i915_boot_snapshot()->memory.uninitialized_windows);
		assert(!reset_commands && !g->retained && !write_maps && !strcmp(g->status, "no guarded GuC data range"));
		firmware_mapping = false;
	}
	fail_second = true;
	probe(true);
	assert(!reset_commands && !g->retained && !strcmp(g->pin_status, "GGTT mapping unavailable"));
	fail_second = false;
	guc_occupied = true;
	probe(true);
	assert(!reset_commands && !g->retained && !strcmp(g->pin_status, "GGTT data changed or occupied"));
	guc_occupied = false;
	if (presenting) {
		/* Block the leading firmware guard and the original ADS page.
		 * The first aligned replacement for each must survive rollback,
		 * upload, context registration and the live presentation test. */
		block_fw = true;
		probe(true);
		assert(!reset_commands && !write_maps && !g->retained &&
		    !strcmp(g->status, "no guarded GuC firmware range"));
		block_fw = false;
		fw_page = 0xfc010;
		ads_shift = 288;
		guc_initial = 0x8000f000;
		probe(true);
		assert(!reset_commands && !g->retained && g->fw_base == fw_page * PAGE &&
		    g->ads_base == (0x12000 + ads_shift) * PAGE);
		/* Reproduce the notebook's exhausted primary range. Protect
		 * the first alternate guards too, then run through live flips. */
		relocate = true;
		fw_page = ARL_GUC_ALT_FW + 1 + ARL_GUC_STRIDE;
		ads_shift = ARL_GUC_ALT_RSA + 277 + ARL_GUC_STRIDE - 0x12000;
		ct_base += ads_shift * PAGE;
	}
	guc_initial = 0x8000f000;
	probe(true);
	assert(!reset_commands && !g->retained && !strcmp(g->pin_status, "skipped, reset unconfirmed"));
	guc_initial = 0;
	reset_reply = RESET_NO_MIA;
	probe(true);
	assert(reset_commands == 1 && !g->retained && !strcmp(g->reset_status, "MIA reset unconfirmed"));
	assert(!starts && !clears && !pm);
	reset_commands = 0;
	reset_reply = RESET_ACK;
	mapped = published = scan_pages = write_maps = 0;
	assert(!mprotect(ecam, sizeof(ecam), PROT_READ));
	i915_boot_probe(&device, mode, &boot);
	assert(g->retained && !pm);
	if (upload_case == PIN_ONLY) {
		assert(!starts && !g->upload_status && !strcmp(g->pin_status, "GGTT pinned, DMA off"));
	} else {
		assert(starts == 1 && clears == 1 && !strcmp(g->pin_status, "GGTT pinned"));
		if (upload_case == DMA_TIMEOUT) {
			assert(!strcmp(g->upload_status, "DMA timeout") && !g->observed_load);
		} else {
			assert(!strcmp(g->upload_status, "DMA complete"));
			assert(!strcmp(g->observed_load, upload_case == BAD_AUTH ? "authentication failed" :
			    upload_case == BOOT_TIMEOUT ? "boot timeout" : "ready, authentication good"));
		}
	}
	assert(!!tile == presenting);
	if (ct_case == CT_OK) {
		const char *outcomes[] = {"log control acknowledged", "unexpected fence",
		    "invalid response frame", "invalid queue descriptor", "response timeout",
		    "log control rejected", "unexpected HXG response", "retry requested",
		    "invalid queue descriptor"};
		assert(sends == 1 && g->ct_exchange && !strcmp(g->ct_exchange, outcomes[ring_case]));
		bool consumed = ring_case == RING_OK || ring_case == RING_FAILURE || ring_case == RING_RETRY;
		if (!copy_case)
			assert(ct_page(0)[512] == (reg_case == REG_OK && context_requests ? 5U : consumed ? 2U : 0U));
		if (consumed)
			assert(g->ct_response == ct_page(2)[1]);
	} else {
		assert(!sends && !g->ct_exchange);
	}
	if (ct_case) {
		const char *status[] = {NULL, "enabled, submission off", "request rejected",
		    "reply timeout", "skipped, authenticated boot required", "retry limit",
		    "invalid acknowledgement"};
		const unsigned sent[] = {0, 7, 4, 1, 0, 3, 3};
		const unsigned acked[] = {0, 7, 3, 0, 0, 0, 2};
		assert(g->ct_status && !strcmp(g->ct_status, status[ct_case]));
		assert(requests == sent[ct_case] && g->ct_acked == acked[ct_case]);
	} else {
		assert(!requests && !g->ct_status);
	}
	if (bcs_trial) {
		unsigned first = guc_pages - 22;
		uint32_t lrc = ct_base - 6 * PAGE;
		assert(g->bcs_lrc == lrc && g->bcs_status);
		const uint32_t *regs = (void *)(test_ram + (first + 11) * PAGE);
		const uint32_t *ring = (void *)(test_ram + (first + 14) * PAGE);
		assert(regs[49] == 1 && regs[51] == first * PAGE && regs[9] == lrc + 4 * PAGE);
		assert(ring[6] == 0x200000 && ring[17] == lrc + 5 * PAGE + 4);
		if (damage) {
			const unsigned submitted[] = {0, 2, 1, 1, 2, 1, 0, 1};
			const unsigned verified[] = {0, 3, 1, 1, 2, 1, 1, 1};
			const char *results[] = {NULL, "damage verified", "copy timeout",
			    "copy data mismatch", "copy data mismatch", "unexpected completion value",
			    "ring advance failed", "update issued, completion unknown"};
			assert(updates == submitted[damage] && g->copies_verified == verified[damage]);
			assert(!strcmp(g->copy_status, results[damage]));
			if (damage == DAMAGE_STALL) {
				assert(context_requests == 3 && ct_page(0)[1] == 23);
				assert(!strcmp(g->bcs_status, "update timeout"));
			} else {
				assert(context_requests == 4 + updates && ct_page(0)[1] == 27 + 3 * updates);
				assert(ct_page(0)[512] == 13 && !strcmp(g->bcs_status,
				    "deregistration confirmed, execution off"));
			}
		} else if (copy_case) {
			const char *outcomes[] = {NULL, "4096 bytes verified", "copy timeout",
			    "copy data mismatch", "unexpected completion value",
			    "enable issued, completion unknown", "4096 bytes verified", NULL, NULL};
			const unsigned counts[] = {0, 4, 4, 4, 4, 2, 3, 0, 0};
			const unsigned heads[] = {0, 13, 13, 13, 13, 2, 6, 2, 0};
			const unsigned tails[] = {0, 27, 27, 27, 27, 20, 24, 3, 0};
			assert(context_requests == counts[copy_case]);
			assert(ct_page(0)[512] == heads[copy_case] && ct_page(0)[1] == tails[copy_case]);
			assert(outcomes[copy_case] ? g->copy_status && !strcmp(g->copy_status,
			    outcomes[copy_case]) : !g->copy_status);
			assert(!strcmp(g->bcs_status, copy_case == COPY_ENABLE ? "enable timeout" :
			    copy_case == COPY_DISABLE ? "disable timeout" :
			    copy_case == COPY_STALE ? "copy preflight failed" :
			    copy_case == COPY_AUTH ? "pinned, CT exchange required" :
			    "deregistration confirmed, execution off"));
		} else {
			unsigned tail = context_requests == 2 ? 19 : context_requests ? 16 : ct_case == CT_AUTH ? 0 : 3;
			assert(ct_page(0)[1] == tail);
			if (stuck_head || pending_event || partial_head) {
				assert(!context_requests && !ct_page(1)[3] && g->ct_boot.tx_tail == 3);
				assert(g->ct_boot.rx_head == 2 && ct_page(0)[512] == 2);
				assert(g->ct_boot.rx_tail == (pending_event ? 4U : 2U));
				assert(g->ct_boot.hxg == (pending_event ? 0x90008003U : 0));
				assert(g->ct_boot.header == (pending_event ? 1U : 0));
				assert(strstr(g->bcs_status, stuck_head ? "H2G head timeout" :
				    pending_event ? "pending G2H" : "invalid CT descriptor"));
			} else if (ct_case == CT_OK && ring_case == RING_OK) {
				if (delayed_head)
					assert(g->ct_boot.polls == 4 && g->ct_boot.tx_head == 3);
				const uint32_t expected[] = {0x2000c, 0x20004502, 1, 1, 3, 1,
				    0, 0, 0, 0, 0, lrc | 0x11d, 0};
				assert(!memcmp(ct_page(1) + 3, expected, sizeof(expected)));
				const char *status[] = {"pinned, registration staged, submission off",
				    "deregistration confirmed, execution off", "registration timeout",
				    "deregistration timeout", "invalid deregistration event",
				    "invalid deregistration event", "invalid context descriptor"};
				assert(reg_case <= REG_BAD_TAIL && !strcmp(g->bcs_status, status[reg_case]));
				assert(context_requests == (reg_case == REG_STALL ? 1U : reg_case ? 2U : 0U));
				if (!reg_case)
					test_pinned_copy();
			} else {
				assert(!context_requests);
				assert(!ct_page(1)[3] && !strcmp(g->bcs_status, "pinned, CT exchange required"));
			}
		}
	} else {
		assert(!g->bcs_lrc && !g->bcs_status);
	}
	assert(reset_commands == 1 && pins == guc_pages && allocations == 1);
	assert(presenting || (!wake_req && !render_req && !gdrst && !dma_ctrl));
	struct pci_device_lease other;
	assert(!pci_device_claim(&device, &other));
	const unsigned rsa = 0x12000 + ads_shift - 276;
	assert(g->fw_base == (fw_page) * PAGE);
	assert(g->ads_base == (0x12000 + ads_shift) * PAGE);
	assert(!guc_entry(fw_page - 1) && !guc_entry(fw_page + fw));
	assert(!guc_entry(rsa - 1) && !guc_entry(rsa + guc_pages - fw));
	for (unsigned i = 0; i < guc_pages; i++) {
		unsigned index = i < fw ? fw_page + i : rsa + i - fw;
		unsigned page = i;
		if (presenting && (i == guc_pages - 3 || i == guc_pages - 1))
			page = i == guc_pages - 3 ? guc_pages - 1 : guc_pages - 3;
		assert(guc_entry(index) == ((2ULL << 52) | (0x100000000ULL + page * PAGE) | 1));
	}
	if (presenting)
		test_present_frames();
}

int main(int argc, char **argv)
{
	uint8_t edid[256];
	struct limine_memmap_entry e = {.base=4096, .length=sizeof(edid),
	    .type=LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE};
	struct limine_memmap_entry gsm = {.base=GSM_BASE, .length=0x800000,
	    .type=LIMINE_MEMMAP_RESERVED};
	struct limine_memmap_entry *entries[] = {&e, &gsm};
	struct limine_memmap_response map = {.entry_count=2, .entries=entries};
	struct limine_framebuffer fb = {.edid=edid, .edid_size=sizeof(edid)};
	timeout_irq = argc == 2 && !strcmp(argv[1], "--irq-timeout");
	silent_irq = argc == 2 && !strcmp(argv[1], "--irq-loss");
	const char *trial = argc == 2 || argc == 4 ? argv[argc - 1] : "";
	if (!strcmp(trial, "--guc-load")) upload_case = LOAD_OK;
	if (!strcmp(trial, "--guc-timeout")) upload_case = DMA_TIMEOUT;
	if (!strcmp(trial, "--guc-stall")) upload_case = BOOT_TIMEOUT;
	if (!strcmp(trial, "--guc-auth")) upload_case = BAD_AUTH;
	const char *ring_tests[] = {"--guc-ct", "--ring-fence", "--ring-short",
	    "--ring-overflow", "--ring-timeout", "--ring-failure", "--ring-origin",
	    "--ring-retry", "--ring-status"};
	for (unsigned i = 0; i < sizeof(ring_tests) / sizeof(ring_tests[0]); i++) {
		if (!strcmp(trial, ring_tests[i])) {
			ct_case = CT_OK;
			ring_case = i;
		}
	}
	if (!strcmp(trial, "--bcs-pin") || !strcmp(trial, "--bcs-timeout") ||
	    !strcmp(trial, "--bcs-auth")) {
		bcs_trial = true;
		ct_case = !strcmp(trial, "--bcs-auth") ? CT_AUTH : CT_OK;
		if (!strcmp(trial, "--bcs-timeout"))
			ring_case = RING_TIMEOUT;
	}
	delayed_head = !strcmp(trial, "--reg-late-head");
	stuck_head = !strcmp(trial, "--reg-stuck-head");
	pending_event = !strcmp(trial, "--reg-pending");
	partial_head = !strcmp(trial, "--reg-partial-head");
	if (delayed_head || stuck_head || pending_event || partial_head) {
		bcs_trial = true;
		reg_case = REG_OK;
		ct_case = CT_OK;
	}
	const char *reg_tests[] = {"--bcs-register", "--reg-stall", "--reg-no-event",
	    "--reg-bad-id", "--reg-bad-type", "--reg-bad-tail", "--reg-auth", "--reg-ct-timeout"};
	for (unsigned i = 0; i < sizeof(reg_tests) / sizeof(reg_tests[0]); i++) {
		if (!strcmp(trial, reg_tests[i])) {
			reg_case = i + 1;
			bcs_trial = true;
			ct_case = reg_case == REG_AUTH ? CT_AUTH : CT_OK;
			if (reg_case == REG_CT_TIMEOUT)
				ring_case = RING_TIMEOUT;
		}
	}
	const char *copies[] = {"--bcs-copy", "--copy-timeout", "--copy-corrupt", "--copy-seqno",
	    "--copy-enable", "--copy-disable", "--copy-stale", "--copy-auth"};
	for (unsigned i = 0; i < sizeof(copies) / sizeof(copies[0]); i++) {
		if (!strcmp(trial, copies[i])) {
			copy_case = i + 1;
			bcs_trial = true;
			ct_case = copy_case == COPY_AUTH ? CT_AUTH : CT_OK;
		}
	}
	const char *damage_tests[] = {"--bcs-damage", "--damage-timeout", "--damage-outside",
	    "--damage-overlap", "--damage-seqno", "--damage-tail", "--damage-stall"};
	for (unsigned i = 0; i < sizeof(damage_tests) / sizeof(damage_tests[0]); i++) {
		if (!strcmp(trial, damage_tests[i])) {
			damage = i + 1;
			copy_case = COPY_OK;
			bcs_trial = true;
			ct_case = CT_OK;
		}
	}
	frame_auth_loss = !strcmp(trial, "--frame-auth-loss");
	frame_stall = !strcmp(trial, "--frame-stall");
	frame_reset = !strcmp(trial, "--frame-reset");
	frame_short = !strcmp(trial, "--frame-short");
	close_timeout = !strcmp(trial, "--frame-close-timeout");
	frame_msi = !strcmp(trial, "--bcs-msi");
	if (!strcmp(trial, "--bcs-present") || frame_msi || frame_auth_loss || frame_stall ||
	    frame_reset || frame_short || close_timeout) {
		presenting = bcs_trial = true;
		copy_case = COPY_OK;
		damage = DAMAGE_OK;
		ct_case = CT_OK;
	}
	if (!strcmp(trial, "--ct-fail")) ct_case = CT_FAIL;
	if (!strcmp(trial, "--ct-timeout")) ct_case = CT_TIMEOUT;
	if (!strcmp(trial, "--ct-auth")) ct_case = CT_AUTH;
	if (!strcmp(trial, "--ct-retry")) ct_case = CT_RETRY;
	if (!strcmp(trial, "--ct-key")) ct_case = CT_KEY;
	if (ct_case)
		upload_case = ct_case == CT_AUTH ? BAD_AUTH : LOAD_OK;
	bool resident = upload_case != PIN_ONLY || !strcmp(trial, "--guc-pin");
	bool flip_test = timeout_irq || silent_irq || (argc == 2 && !strcmp(argv[1], "--flip"));
	if (argc >= 2) {
		if (flip_test || !strcmp(argv[1], "--synthetic") || (argc == 2 && resident)) {
			test_edid(edid);
		} else {
			FILE *file = fopen(argv[1], "rb");
			assert(file && fread(edid, 1, sizeof(edid), file) == sizeof(edid));
			fclose(file);
		}
		boot = (struct boot_info){.memmap=&map, .framebuffer=&fb,
		    .hhdm_offset=(uintptr_t)edid - 4096};
		have_edid = true;
	}
	memset(ecam, 0xff, sizeof(ecam));
	uint32_t *cfg = ecam + (2U << 15) / 4;
	memset(cfg, 0, PAGE);
	cfg[0] = 0x7d518086;
	cfg[1] = 6;
	cfg[2] = 0x03000003;
	cfg[4] = 0x1800000c;
	cfg[5] = 0x40;
	cfg[6] = 0x0c;
	cfg[7] = 0x40;
	cfg[11] = 0x20651ee7;
	cfg[0xfc / 4] = 0x90000000;
	assert(pci_enumerate(found, NULL));
	test_firmware();
	test_msi(cfg);
	test_gsm_window();
	if (flip_test) {
		test_persistent_flip();
		return 0;
	}
	probe(true);
	const struct i915_snapshot *s = i915_boot_snapshot();
	assert(s->gt.major == 12 && s->gt.release == (presenting ? 74 : 71) && s->gt.step == (presenting ? 4 : 3) &&
	    !s->gt.estimated && s->gt.uc_index == 9 && s->gt.doorbells_per_sqidi == (presenting ? 1 : 64));
	assert(s->link.lanes == 4 && s->link.h.active == 3120 && s->link.v.total == 2208);
	assert(!aux_maps && !s->aux_status);
	assert(s->measured_millihz == 120000);
	assert(published == (have_edid ? 120000U : 0U));
	assert(!s->memory.mapped_pages && !scan_pages);
	mode = I915_MEMORY;
	probe(true);
	assert(!aux_maps && scan_pages > 2048);
	assert(!s->memory.error && s->memory.mapped_pages == FRAME_PAGES + 3);
	assert(s->memory.unique_dsm_pages == FRAME_PAGES + 1);
	assert(s->memory.largest_zero_run == (1U << 20) - 1 - 8194);
	assert(s->memory.largest_unmapped_dsm_run == 124 * 256 - 10001);
	assert(s->memory.candidate[0] == 65537);
	assert(s->memory.candidate[1] == 0x13201);
	assert(strstr(s->memory.buffer_status, "GGTT copies, restored and released"));
	assert(s->memory.blt_status && strstr(s->memory.blt_status, "PPGTT and BCS0 ring verified in RAM, GuC registration encoded"));
	assert(!strcmp(s->guc.status, "no module"));
	static uint32_t image[1250] = {
		[0]=6, [1]=225, [2]=0x10000, [4]=0x8086, [6]=1250,
		[7]=96, [8]=96, [9]=1, [16]=0x460c01, [17]=0x010200,
		[1024]=0x1234, [1152]=0x5678, [1153]=0xdeadbeef
	};
	struct limine_file guc = {.address=image, .size=sizeof(image)};
	boot.i915_guc = &guc;
	unsigned ads_start = 3 + I915_GUC_LOG_PAGES;
	image[30] = 4097;
	guc_pages = ads_start + 11;
	memset(test_ram + 2 * PAGE, 0xff, (guc_pages - 2) * PAGE);
	probe(true);
	assert(!strcmp(s->guc.status, "DMA setup verified in RAM, upload off"));
	assert(!memcmp(test_ram, image, 4612) && !test_ram[4612]);
	assert(!memcmp(test_ram + 2 * PAGE, (uint8_t *)image + 4228, 384));
	for (unsigned i = 384; i < PAGE; i++)
		assert(!test_ram[2 * PAGE + i]);
	for (unsigned i = 3 * PAGE; i < ads_start * PAGE; i++)
		assert(!test_ram[i]);
	size_t fixed;
	const void *ads = i915_guc_ads_build(&s->gt, I915_GUC_ADS_BASE, 4097, &fixed);
	assert(ads && !memcmp(test_ram + ads_start * PAGE, ads, fixed));
	for (unsigned i = ads_start * PAGE + fixed; i < guc_pages * PAGE; i++)
		assert(!test_ram[i]);
	image[30] = UINT32_MAX;
	probe(true);
	assert(!s->guc.staged && strstr(s->guc.status, "ADS size"));
	image[30] = 4097;
	assert(!wake_maps && !s->guc.wopcm_status);
	mode = I915_WOPCM;
	fail_guc_pin = 3;
	probe(true);
	assert(!strcmp(s->guc.status, "firmware pin failed") && !wake_maps && !s->guc.staged);
	fail_guc_pin = guc_pages;
	probe(true);
	assert(!strcmp(s->guc.status, "firmware pin failed") && !wake_maps && !s->guc.staged);
	fail_guc_pin = 0;
	const char *results[] = {
		[WAKE_OK]="locked, firmware fits", [BUSY]="forcewake busy",
		[RENDER_BUSY]="forcewake busy", [RENDER_TIMEOUT]="forcewake timeout",
		[RENDER_STUCK]="forcewake release timeout", [RENDER_LOST]="forcewake lost",
		[NO_ACK]="forcewake timeout", [STUCK]="forcewake release timeout",
		[UNLOCKED]="missing firmware lock", [SMALL]="firmware too large",
		[OVERFLOW]="invalid partition", [PRIVILEGED]="invalid partition",
		[BAD_READ]="invalid GT read", [RESET_BUSY]="GT reset timeout",
		[RESET_DONE]="locked, firmware fits", [RESET_INVALID]="invalid GDRST read",
		[RESET_DURING]="GT reset during probe", [MAP_FAIL]="GT mapping failed"
	};
	for (wake_case = WAKE_OK; wake_case <= MAP_FAIL; wake_case++) {
		probe(true);
		assert(s->guc.staged && !strcmp(s->guc.wopcm_status, results[wake_case]));
		assert(!wake_req && !wake_ack && !render_req && !render_ack && !gdrst);
		if (wake_case == RENDER_BUSY || wake_case == RENDER_LOST || wake_case == RENDER_TIMEOUT)
			assert(!s->guc.observed_load && !s->guc.wopcm_size);
		if (wake_case == RESET_BUSY || wake_case == RESET_INVALID || wake_case == RESET_DURING)
			assert(!s->guc.observed_load && !s->guc.wopcm_size);
		if (wake_case == RESET_DONE)
			assert(wake_ticks >= 6);
		if (wake_case == WAKE_OK) {
			assert(s->guc.wopcm_base == 0x40000 && s->guc.wopcm_size == 0x200000);
			assert(s->guc.bootrom == 5 && s->guc.ukernel == 0xf0 && s->guc.auth == 2);
		}
	}
	wake_case = WAKE_OK;
	const struct { uint32_t dma, status; bool finish; const char *result; } samples[] = {
		{0, 0x8000f00a, false, "ready, authentication good"},
		{0, 0xf000, false, "ready, authentication unconfirmed"},
		{0, 0x4000f000, false, "authentication failed"},
		{0, 0xa0, false, "authentication failed"},
		{0, 0x7100, false, "boot failure"},
		{0, 0xe8, false, "boot failure"},
		{0, 1, false, "in reset"},
		{0x11, 0x8000f000, false, "DMA timeout"},
		{0x11, 0x100, true, "DMA finished, boot pending"},
		{0x11, 0x8000f000, true, "ready, authentication good"},
		{0x211, 0, false, "other DMA active"},
		{UINT32_MAX, 0, false, "invalid DMA read"}
	};
	for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
		dma_initial = samples[i].dma;
		guc_initial = samples[i].status;
		finish_dma = samples[i].finish;
		probe(true);
		assert(s->guc.observed_load && !strcmp(s->guc.observed_load, samples[i].result));
		assert(!dma_ctrl && !wake_req && !wake_ack);
	}
	mode = I915_GUC_RESET;
	const struct {
		uint32_t dma, status;
		int wake, reply;
		unsigned commands;
		const char *result;
	} resets[] = {
		{0, 0, WAKE_OK, RESET_ACK, 1, "MIA reset confirmed"},
		{0, 0, WAKE_OK, RESET_HANG, 1, "GT reset timeout"},
		{0, 0, WAKE_OK, RESET_NO_MIA, 1, "MIA reset unconfirmed"},
		{0, 0, WAKE_OK, RESET_RACE, 1, "concurrent GT reset"},
		{0, 1, WAKE_OK, RESET_ACK, 0, "already in reset"},
		{0, 0x8000f000, WAKE_OK, RESET_ACK, 0, "skipped, controller state nonzero"},
		{0x11, 0, WAKE_OK, RESET_ACK, 0, "skipped, reset or DMA busy"},
		{0, 0, UNLOCKED, RESET_ACK, 0, "skipped, prerequisites unavailable"},
		{0, 0, RENDER_TIMEOUT, RESET_ACK, 0, "skipped, probe incomplete"},
		{0, 0, RENDER_BUSY, RESET_ACK, 0, "skipped, probe incomplete"}
	};
	for (unsigned i = 0; i < sizeof(resets) / sizeof(resets[0]); i++) {
		dma_initial = resets[i].dma;
		guc_initial = resets[i].status;
		wake_case = resets[i].wake;
		reset_reply = resets[i].reply;
		reset_commands = 0;
		probe(true);
		assert(reset_commands == resets[i].commands);
		assert(s->guc.reset_status && !strcmp(s->guc.reset_status, resets[i].result));
		assert(!dma_ctrl && !guc_status && !gdrst && !wake_ack && !render_ack);
	}
	mode = I915_WOPCM;
	wake_case = WAKE_OK;
	dma_initial = guc_initial = 0;
	unsigned before = wake_maps;
	guc.size = 4611;
	probe(true);
	assert(!strcmp(s->guc.status, "invalid CSS layout") && wake_maps == before);
	if (argc == 2 && resident) {
		guc.size = sizeof(image);
		expected_dma = 4228;
		test_guc_resident(2);
		return 0;
	}
	if (argc >= 3) {
		static unsigned char blob[(2U << 20) + 1];
		FILE *file = fopen(argv[2], "rb");
		assert(file);
		guc.address = blob;
		guc.size = fread(blob, 1, sizeof(blob), file);
		assert(!ferror(file) && feof(file));
		fclose(file);
		struct i915_guc_info parsed;
		assert(i915_guc_parse(blob, guc.size, &parsed));
		unsigned rsa = (parsed.dma_bytes + parsed.signature_bytes + PAGE - 1) / PAGE;
		ads_start = rsa + 1 + I915_GUC_LOG_PAGES;
		guc_pages = ads_start + i915_guc_ads_pages(parsed.private_bytes);
		assert(guc_pages <= FRAME_PAGES);
		memset(test_ram + ads_start * PAGE, 0xff, (guc_pages - ads_start) * PAGE);
		probe(true);
		assert(!strcmp(s->guc.status, "DMA setup verified in RAM, upload off"));
		assert(!strcmp(s->guc.wopcm_status, "locked, firmware fits"));
		assert(!memcmp(test_ram, blob, s->guc.dma_bytes + s->guc.signature_bytes));
		ads = i915_guc_ads_build(&s->gt, I915_GUC_ADS_BASE, parsed.private_bytes, &fixed);
		assert(ads && !memcmp(test_ram + ads_start * PAGE, ads, fixed));
		for (unsigned i = ads_start * PAGE + fixed; i < guc_pages * PAGE; i++)
			assert(!test_ram[i]);
		assert(!memcmp(test_ram + rsa * PAGE,
		    blob + s->guc.dma_bytes, s->guc.signature_bytes));
		if (argc == 4 && resident) {
			expected_dma = parsed.dma_bytes;
			test_guc_resident(rsa);
			return 0;
		}
	}
	mode = I915_MEMORY;
	boot.i915_guc = NULL;
	guc_pages = 0;
	occupied = true;
	probe(true);
	assert(strstr(s->memory.buffer_status, "candidate changed"));
	occupied = false;
	mode = I915_BIND;
	probe(true);
	if (have_edid) {
		assert(write_maps == 26 && strstr(s->memory.buffer_status, "hardware GGTT bound"));
		occupied = true;
		probe(true);
		assert(write_maps == 26 && strstr(s->memory.buffer_status, "binding failed"));
		occupied = false;
		fail_second = true;
		probe(true);
		assert(write_maps == 13 && strstr(s->memory.buffer_status, "window unavailable"));
		fail_second = false;
		gsm.type = LIMINE_MEMMAP_USABLE;
		probe(true);
		assert(!write_maps && strstr(s->memory.buffer_status, "window unavailable"));
		gsm.type = LIMINE_MEMMAP_RESERVED;
	} else {
		assert(!write_maps && strstr(s->memory.buffer_status, "requires verified"));
	}
	mode = I915_MEMORY;
	fragmented = true;
	probe(true);
	assert(!s->memory.candidate[0] && strstr(s->memory.buffer_status, "insufficient"));
	fragmented = false;
	changed_entry = true;
	probe(true);
	assert(!published && !s->memory.mapped_pages && strstr(s->memory.error, "changed"));
	changed_entry = false;
	opaque_local = true;
	probe(true);
	assert(!s->memory.error && s->memory.opaque_local_pages == 1);
	assert(!s->memory.largest_unmapped_dsm_run && s->memory.candidate[0] == 65537 + 512);
	opaque_local = false;
	invalid_local = true;
	probe(true);
	assert(!published && !s->memory.unique_dsm_pages && strstr(s->memory.error, "unknown"));
	invalid_local = false;
	mode = I915_DISPLAY;
	source--;
	probe(true);
	assert(!published && !s->measured_millihz && strstr(s->frame_status, "source differs"));
	source++;
	for (unsigned i = 0; i < 2; i++) {
		scalers[i] = 1U << 31;
		probe(true);
		assert(!published && !s->measured_millihz && strstr(s->frame_status, "scaler enabled"));
		scalers[i] = UINT32_MAX;
		probe(true);
		assert(!published && strstr(s->frame_status, "unavailable"));
		scalers[i] = 0;
	}
	frame_step = 0;
	probe(true);
	assert(!s->measured_millihz && !published);
	frame_step = 2;
	probe(true);
	assert(!s->measured_millihz);
	frame_step = 1;
	vrr = true;
	probe(true);
	assert(s->link.vrr && !s->measured_millihz && !published);
	vrr = false;
	mode = I915_AUX;
	psr = true;
	probe(true);
	assert(s->link.psr && !aux_maps && !published && !s->sink.revision);
	psr = false;
	psr2 = true;
	probe(true);
	assert(s->link.psr2 && !aux_maps && !published && !s->sink.revision);
	psr2 = false;
	probe(true);
	assert(aux_maps == 1 && sends == 6 && s->sink.revision == 0x14);
	assert(s->sink.status_valid && s->sink.clock_recovered && s->sink.channel_eq);
	assert(s->sink.dsc == I915_DSC_ON && s->sink.payload_kbps == 17280000);
	assert(s->link.bpc == 8);
	assert(s->sink.max_lanes == 4 && s->sink.lane_kbps == 5400000);
	assert(s->link.clock_khz == 900864 && s->link.millihz == 120000);
	slow = indexed = true;
	ddi |= 1U << 20;
	probe(true);
	assert(s->link.bpc == 10 && s->sink.dsc == I915_DSC_OFF);
	assert(s->sink.payload_kbps == 19200000);
	assert(aux_maps == 2 && sends == 14 && s->sink.lane_kbps == 6000000);
	assert(s->link.clock_khz == 900864 && s->link.millihz == 60000);
	assert(s->measured_millihz == 60000);
	assert(published == (have_edid ? 60000U : 0U));
	lane_status = 0x00777700;
	probe(true);
	assert(s->sink.clock_recovered && !s->sink.channel_eq);
	lane_status = 0x00776701;
	probe(true);
	assert(!s->sink.clock_recovered && !s->sink.channel_eq);
	lane_status = 0x10000000;
	probe(true);
	assert(!s->sink.status_valid && s->sink.lane_kbps && strstr(s->aux_status, "NACK"));
	lane_status = 0x00777701;
	dsc_nack = true;
	probe(true);
	assert(s->sink.dsc == I915_DSC_UNKNOWN && s->link.millihz == 60000);
	assert(strstr(s->aux_status, "NACK"));
	dsc_nack = false;
	zero_n = true;
	probe(true);
	assert(!s->link.clock_khz && !s->link.millihz);
	power |= 1U << 28;
	probe(true);
	assert(!s->link.lanes);
	power = 0x80000008;
	conf = 0x80000000;
	probe(true);
	assert(!s->link.lanes);
	conf = 0xc0000000;
	ddi = 0x92000006;
	probe(true);
	assert(!s->link.lanes);
	ddi = 0x8a000006;
	cfg[11]++;
	probe(false);
	cfg[11]--;
	cfg[2]--;
	probe(false);
	cfg[2]++;
	cfg[4] = device.bars[0] = 0x0c;
	probe(false);
	cfg[4] = device.bars[0] = 0x1800100c;
	probe(false);
	assert(aux_maps == 7 && sends == 52);
	uint32_t sequence;
	assert(!i915_frame_attach(&device) && !i915_frame_counter(&sequence));
	cfg[4] = device.bars[0] = 0x1800000c;
	mode = I915_DISPLAY;
	zero_n = slow = indexed = false;
	probe(true);
	conf = 0x80000000;
	assert(!i915_frame_attach(&device) && !frame_counter);
	conf = 0xc0000000;
	assert(i915_frame_attach(&device) == have_edid);
	if (have_edid) {
		struct pci_device_lease other;
		assert(!pci_device_claim(&device, &other));
		assert(!i915_frame_attach(&device));
		*frame_counter = UINT32_MAX;
		assert(i915_frame_counter(&sequence) && sequence == UINT32_MAX);
		*frame_counter = 0;
		assert(i915_frame_counter(&sequence) && !sequence);
		volatile uint32_t *pipe = frame_counter - 0x40 / 4;
		*frame_counter = 99;
		pipe[0x1ac / 4] = 0x300000;
		assert(!i915_frame_counter(&sequence) && !sequence);
		pipe[0x19c / 4] = 0x300000;
		assert(!i915_frame_counter(&sequence));
		pipe[0x1ac / 4] = pipe[0x19c / 4] = 0x200000;
		pipe[0x180 / 4] = 0;
		assert(!i915_frame_counter(&sequence));
		pipe[0x180 / 4] = 0x84000000;
		pipe[2] = 0x80000000;
		assert(!i915_frame_counter(&sequence));
		pipe[2] = conf;
		assert(i915_frame_counter(&sequence) && sequence == 99);
	} else {
		assert(!i915_frame_counter(&sequence));
	}
	return 0;
}
