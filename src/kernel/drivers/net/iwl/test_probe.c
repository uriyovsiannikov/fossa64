#include "stage.h"
#include "kernel/rdseed.h"
#include "radio.h"
#include "boot.h"
#include <assert.h>
#include <string.h>
#include "kernel/driver_api.h"

#include <stdio.h>
#include <stdlib.h>
#include "test_memory.h"

static uint8_t *image;
static size_t image_size;

int module_init(void);

static struct pci_device_info card = {
	.vendor_id = 0x8086, .device_id = 0x7740, .header_type = 0x80,
	.class_code = 2, .subclass = 0x80, .device = 20, .function = 3,
	.command = 2
};
static uint32_t subsystem = 0x00748086;
static uint32_t csr[0x280c / 4] = {
	[0x28 / 4] = 0x460, [0x450 / 4] = 0x80930, [0x9c / 4] = 0x10a100
};
static const char *bootargs = "";
static uint16_t command;
static unsigned int writable_maps, command_writes;
static bool simulate_boot;
static unsigned int master_delay;
static bool omit_echo_reply;
static unsigned int claims, releases, unmaps;
static bool duplicate, map_failed;
static char log_text[2048];

uint32_t kernel_driver_api_version(void) { return KERNEL_DRIVER_API_VERSION; }
const char *kernel_info_bootargs(void) { return bootargs; }
enum scenario { ECHO, SCAN, BAD_NVM, BAD_UID, KILLED, NO_DONE, WRONG_SKU, ABORTED, NO_ALIVE, FW_ASSERT };
static enum scenario mode;
static unsigned int submitted;
static struct net_device *wlan;
static bool secure;
static unsigned int auth_failure;
static bool protected_session, mismatch;
static wlan_control_fn control;
int module_prepare_unload(void);

bool kernel_driver_wlan_attach(struct net_device *device, wlan_control_fn fn)
{
	wlan=device;
	control=fn;
	return true;
}

enum kernel_rdseed_result kernel_rdseed_bytes(void *buf, size_t n)
{
	if (secure) { memset(buf,'S',n); return KERNEL_RDSEED_OK; }
	return KERNEL_RDSEED_NOT_READY;
}

static uint8_t *
reply(struct iwl_queue_memory *q, unsigned int id, unsigned int seq, size_t length)
{
	unsigned int i = q->rx_head++;
	assert(i < IWL_RX_INITIAL);
	q->used_rx[i].id = i + 1;
	uint8_t *p = q->data[i];
	p[0] = length + 4;
	p[1] = (length + 4) >> 8;
	p[4] = id;
	p[5] = id >> 8;
	p[6] = seq;
	p[7] = seq >> 8;
	return p + 8;
}

static uint8_t station_channel = 6;
static enum { STATIC_NVM, MCC_149, MCC_FALLBACK, MCC_DENIED, MCC_TRUNCATED } profile;
static unsigned int mcc_requests;

#include "test_ap.h"
#include "test_dhcp.h"

static void
beacon(struct iwl_queue_memory *q, uint8_t channel, uint8_t energy)
{
	uint8_t *b = reply(q, 0xc1, 0x8000, secure ? 128 : 106);
	b[0] = secure ? 64 : 42;
	if (secure) memcpy(b+106,iwl_client_rsn,22);
	b[12] = 3;
	b[40] = energy;
	b[42] = channel;
	b[64] = 0x80;
	b[80] = channel == station_channel ? 2 : 4; b[96]=100; b[98]=secure ? 17 : 1;
	b[101] = 4;
	memcpy(b + 102, "lab\n", 4);
}

static void
respond_mcc(struct iwl_queue_memory *q, const uint8_t *cmd)
{
	assert(profile && cmd[2] == submitted && !cmd[3] && cmd[4] == 28 && !cmd[5]);
	assert(!memcmp(cmd+8, ++mcc_requests == 2 ? "SU\x05" : "ZZ\x10", 3));
	for (unsigned int i = 11; i < 36; i++)
		assert(!cmd[i]);
	// start in the world domain. only CHUB supplies the new country
	bool world = mcc_requests == 1;
	bool truncated = mcc_requests == 3 && profile == MCC_TRUNCATED;
	uint8_t *p = reply(q, world ? 0xc8 : 0x1c8, submitted++, truncated ? 20 : 20+51*4);
	p[0] = mcc_requests > 2;
	p[4] = world ? '0' : 'S';
	p[5] = world ? '0' : 'U';
	p[16] = 51;
	if (truncated)
		return;
	p[20 + 8*4] = profile == MCC_DENIED ? 1 : 9;
	p[20 + 42*4] = world || profile == MCC_DENIED ? 1 : profile == MCC_FALLBACK ? 25 : 9;
}

static void
respond(struct iwl_queue_memory *q)
{
	static const unsigned int ids[] = {0x203, 0x16a, 0xc02, 0x198, 0x10c, 0x10d};
	static const size_t sizes[] = {4, 28, 4, 4, 12, IWL_SCAN_BYTES};
	unsigned int door = csr[0x460/4];
	if (door & (512U << 16)) {
		if (!q->rx_head) {
			uint8_t *alive = reply(q, 1, 0x8000, 152);
			alive[0] = 0xfe;
			alive[1] = 0xca;
			alive[2] = mode == KILLED;
			alive[4] = 100;
			alive[116] = mode == WRONG_SKU ? 2 : 1;
		} else if (q->rx_head == 1 && csr[0x444/4] == 0x03d05c04) {
			assert(csr[0x444/4] == 0x03d05c04 && csr[0x44c/4] == (1U<<20));
			reply(q, 0xcfe, 0x8000, 4);
		}
		return;
	}
	if (door == submitted)
		return;
	if (door>>16) {
		static unsigned int last[3];
		unsigned int num=door>>16;
		assert(num==1 || num==2);
		if (last[num]==(door&65535)) return;
		last[num]=door&65535;
		const uint8_t *frame=q->tx[num-1].frame+32;
		assert((q->tx[num-1].frame[21]&1)==(station_channel>14));
		assert(frame[4]==2);
		if (num==1 && frame[0]!=0xc0) assert(protected_session);
		if (auth_failure==WLAN_MGMT_TX_TIMEOUT && !mismatch) return;
		uint8_t *tx=reply(q,0x1c,0x8000,48);
		tx[0]=1; tx[36]=num; tx[40]=1; tx[44]=door;
		if (mismatch) { tx[36]=num+1; return; }
		if (auth_failure==WLAN_MGMT_TX_FAILED) { tx[40]=0x83; return; }
		if (auth_failure==WLAN_MGMT_NO_RESPONSE) return;
		if (num==1 && frame[0]!=0xc0) {
			uint8_t *r=reply(q,0xc1,0x8000,94);
			r[0]=30; r[12]=3; r[42]=station_channel;
			r+=64;
			r[0]=frame[0] ? 0xb0 : 0x10;
			memcpy(r+4,wlan->mac_address,6);
			r[10]=r[16]=2;
			if (frame[0]) {
				r[26]=2;
				if (auth_failure==WLAN_MGMT_REJECTED) r[28]=13;
			}
			else {
				r[28]=7;
				if (secure) start_keys(q);
			}
		} else if (num==2) {
			if (secure && !serve_dhcp) {
				check_key(q, frame, q->tx[1].bytes[(door-1)&255]);
				return;
			}
			assert(frame[0]==8);
			if (serve_dhcp) {
				dhcp_reply(q, frame, q->tx[1].bytes[(door-1)&255]);
				return;
			}
			uint8_t *r=reply(q,0xc1,0x8000,100);
			r[0]=36; r[12]=3; r[42]=station_channel;
			r+=64;
			r[0]=8; r[1]=2; r[10]=r[16]=2;
			memcpy(r+4,wlan->mac_address,6);
			memcpy(r+24,frame+24,12);
		}
		return;
	}
	assert(door == submitted + 1);
	const uint8_t *c=q->radio_commands[submitted];
	unsigned int op=c[0] | c[1]<<8;
	if (op==0x1c8) {
		respond_mcc(q,c);
		return;
	}
	if (submitted>=6) {
		if (op==0x10d) {
			if (profile && mcc_requests==1) {
				assert(c[17]==8 && c[53]==2 && c[60]==9 && c[68]==149);
				beacon(q,9,65);
				memcpy(reply(q,0xc9,0x8000,4),"SU\x05",4);
				beacon(q,149,35);
			}
			uint8_t *done=reply(q,15,0x8000,16);
			done[0]=done[6]=1;
		}
		if (op==0x108)
			assert(c[16]==station_channel && c[20]==(station_channel<=14));
		if (op==0x305) {
			assert(c[4]==24 && !c[8] && !c[16]);
			bool add=c[12]==1;
			assert(add || c[12]==3);
			assert(add!=protected_session);
			protected_session=add;
			if (add) assert((c[20]+256*c[21])==878);
			// exercise both orders of ACK and asynchronous notification
			if (secure) reply(q,op,submitted,0);
			if (!add || auth_failure!=WLAN_MGMT_SESSION_TIMEOUT) {
				uint8_t *n=reply(q,0x3fb,0x8000,16);
				n[4]=auth_failure!=WLAN_MGMT_SESSION_DENIED;
				n[8]=add;
				if (!n[4]) protected_session=false;
			}
			if (!secure) reply(q,op,submitted,0);
			submitted++;
			return;
		}
		if (op==0x517 && !c[8]) {
			uint8_t *rsp=reply(q,op,submitted++,8);
			rsp[0]=c[16]==15 ? 1 : 2;
		} else reply(q,op,submitted++,0);
		return;
	}
	unsigned int slot = submitted++, id = ids[slot];
	const struct iwl_cmd_desc *d = &q->commands[slot];
	const uint8_t *p = memory + d->tb[0].address;
	assert(p == q->radio_commands[slot] && (p[0] | p[1]<<8) == (int)id);
	assert(p[2] == slot && !p[3] && !p[6] && !p[7]);
	assert((unsigned int)(p[4] | p[5]<<8) == sizes[slot]);
	if (sizes[slot] > 12) {
		assert(d->count == 2 && d->tb[0].length == 20);
		assert(d->tb[1].address == d->tb[0].address + 20);
		assert(d->tb[1].length == sizes[slot] - 12);
	} else {
		assert(d->count == 1 && d->tb[0].length == sizes[slot] + 8);
	}
	p += 8;
	if (!slot)
		assert(p[0] == 4);
	if (slot == 1) {
		assert(p[2] == 0x33);
		reply(q, 4, 0x8000, 0); // INIT_COMPLETE before PHY response
	}
	if (slot == 2) {
		uint8_t *n = reply(q, id, slot, IWL_NVM_BYTES);
		n[4] = 42;
		n[8] = 3;
		n[12] = mode == BAD_NVM ? 0 : 1;
		n[16] = 3;
		n[24] = 51;
		if (profile) {
			n[20] = 1;
			n[28 + 8*4] = n[28 + 42*4] = 1;
		} else n[28 + 5*4] = 9;
		return;
	}
	if (slot == 3)
		assert(p[0] == 1);
	if (slot == 4)
		assert(p[4] == 1 && p[8] == 3);
	if (slot == 5) {
		assert(p[0] == 1 && p[9] == 8 && p[45] == 1 && p[52] == 6);
		beacon(q, station_channel, 54);
		if (mode != NO_DONE) {
			uint8_t *done = reply(q, 15, 0x8000, 16);
			done[0] = mode == BAD_UID ? 2 : 1;
			done[6] = mode == ABORTED ? 2 : 1;
		}
	}
	reply(q, id, slot, 0);
}

uint64_t timer_monotonic_ns(void)
{
	static uint64_t now;
	if (csr[0x024 / 4] & (1U << 31)) {
		assert(!(command & 4) && (csr[0] & (1U << 22)));
		csr[0] &= ~(1U << 22);
		csr[0x118 / 4] = 0;
		csr[0x024 / 4] = 0x19000000;
	} else if (simulate_boot) {
		if (csr[0x024 / 4] & (1U << 29)) {
			assert(!csr[0x00c / 4]);
			csr[0x024 / 4] |= 1U << 28;
		} else if (!(csr[0] & 2)) {
			if (command & 4) {
				assert(master_delay && !csr[0x118 / 4]);
				if (!--master_delay)
					csr[0x024 / 4] &= ~(1U << 28);
			}
			if (csr[0x024 / 4] & (1U << 6))
				csr[0x024 / 4] |= (1U << 20) | (1U << 27);
			csr[0x008 / 4] = 0;
		} else if (!csr[0x460 / 4]) {
			assert(command == 0x406 && csr[0x00c / 4] == 0x80000001U);
			assert(csr[0x05c/4] == 4 && csr[0x0a8/4] == 0x800fffff);
			assert(csr[0x448/4] == 0x03a200b0);
			assert(!csr[0x444/4] && !csr[0x44c/4]);
			assert(memory[csr[0x118/4] + 4096] == 0x61);
			assert(!(csr[0x024 / 4] & (1U << 28)));
			assert(csr[0x024 / 4] & (1U << 7));
			assert(csr[0x02c / 4] == 0x01010101);
			assert(csr[0x118 / 4] && csr[0x120 / 4] && csr[0x128 / 4]);
			csr[0x2808 / 4] = 0; // emulate W1C
			if (mode == NO_ALIVE || mode == FW_ASSERT) {
				// BZ software error after IML, before ALIVE
				csr[0x008 / 4] = 0x22;
				csr[0x12c / 4] = 1;
				csr[0x2808 / 4] = 0x22;
				csr[0x41c / 4] = mode == FW_ASSERT ? 0x20000088 : 0;
				memory[csr[0x118 / 4] + 8192] = 7;
			} else {
				csr[0x008 / 4] = 1;
			}
		} else {
			uint64_t rx_head;
			memcpy(&rx_head, memory + csr[0x118 / 4] + 16, sizeof(rx_head));
			struct iwl_queue_memory *q = (void *)(memory + rx_head -
			    offsetof(struct iwl_queue_memory, rx_head));
			if (mode != ECHO) {
				respond(q);
			} else if (csr[0x460 / 4] == ((512U << 16) | IWL_RX_INITIAL)) {
				q->data[0][0] = 148;
				q->data[0][4] = 1;
				q->data[0][8] = 0xfe;
				q->data[0][9] = 0xca;
				q->data[0][12] = 100;
				q->used_rx[0].id = 1;
				q->rx_head = 1;
			} else if (!omit_echo_reply) {
				assert(csr[0x460 / 4] == 1 && q->rx_head == 1);
				const struct iwl_cmd_desc *desc = &q->commands[0];
				const uint8_t *request = memory + desc->tb[0].address;
				assert(desc->count == 1 && desc->tb[0].length == 12);
				assert(request == q->first_command);
				q->data[1][0] = 8;
				memcpy(q->data[1] + 4, request, 4);
				memcpy(q->data[1] + 8, request + 8, 4);
				q->used_rx[1].id = 2;
				q->rx_head = 2;
			}
		}
	}
	return now += 1000000;
}
static unsigned int requests;
void klog_u64(uint64_t value)
{
	char text[32];
	snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
	klog(text);
}

bool kernel_driver_firmware(const char *name, driver_firmware_consumer consume,
    void *context)
{
	if (!strcmp(name, IWL_PNVM_NAME)) {
		static const uint32_t tlvs[] = {
			64,12,1,0,0, 58,4,0x010a0046, 19,8,0,7, 19,8,4,8
		};
		return consume((const uint8_t *)tlvs, sizeof(tlvs), context);
	}
	assert(strcmp(name, IWL_FW_NAME) == 0 && releases == claims);
	requests++;
	if (image)
		return consume(image, image_size, context);
	return consume((const uint8_t *)"bad", 3, context);
}

void klog(const char *s)
{
	assert(strlen(log_text) + strlen(s) < sizeof(log_text));
	strcat(log_text, s);
}

bool pci_enumerate(pci_device_callback callback, void *ctx)
{
	log_text[0] = 0;
	return callback(&card, ctx) && (!duplicate || callback(&card, ctx));
}

bool pci_config_read(uint16_t segment, uint8_t bus, uint8_t device,
    uint8_t function, uint16_t offset, unsigned int width, uint32_t *value)
{
	assert(!segment && !bus && device == 20 && function == 3);
	if (offset == 4 && width == 16)
		*value = command;
	else {
		assert(offset == 0x2c && width == 32);
		*value = subsystem;
	}
	return true;
}

bool pci_config_write(uint16_t segment, uint8_t bus, uint8_t device,
    uint8_t function, uint16_t offset, unsigned int width, uint32_t value)
{
	assert(!segment && !bus && device == 20 && function == 3);
	assert(offset == 4 && width == 16 && releases < claims);
	command_writes++;
	command = value;
	// on the laptop GP_CNTRL bit 28 follows PCI bus master disable
	if (command & 4)
		master_delay = 3;
	else
		assert(!csr[0x00c / 4]);
			csr[0x024 / 4] |= 1U << 28;
	return true;
}

bool pci_device_claim(const struct pci_device_info *pci, struct pci_device_lease *d)
{
	assert(pci->device_id == card.device_id);
	d->generation = ++claims;
	return true;
}

bool pci_bar_probe_size(const struct pci_device_lease *d, unsigned int index,
    struct pci_bar_resource *bar)
{
	assert(d->generation == claims && index == 0);
	*bar = (struct pci_bar_resource){.type = PCI_BAR_MEMORY64,
	    .base = 0x4019274000ULL, .aperture_size = 16384};
	return true;
}

bool pci_mmio_map_readonly(const struct pci_device_lease *d,
    const struct pci_bar_resource *bar, uint64_t offset, size_t length,
    struct pci_mmio_lease *mapping)
{
	assert(d->generation == claims && bar->base == 0x4019274000ULL);
	assert(offset == 0 && length == 0xa0);
	mapping->generation = claims;
	return !map_failed;
}

bool pci_mmio_map(const struct pci_device_lease *d,
    const struct pci_bar_resource *bar, uint64_t offset, size_t length,
    struct pci_mmio_lease *mapping)
{
	assert(d->generation == claims && bar->base == 0x4019274000ULL);
	assert(offset == 0 && length == sizeof(csr));
	writable_maps++;
	mapping->generation = claims;
	return true;
}

bool pci_mmio_lease_address(const struct pci_mmio_lease *mapping, volatile void **p)
{
	assert(mapping->generation == claims);
	*p = csr;
	return true;
}

bool pci_mmio_release(struct pci_mmio_lease *mapping)
{
	assert(mapping->generation == claims && releases < claims);
	unmaps++;
	return true;
}

bool pci_device_release(struct pci_device_lease *d)
{
	assert(d->generation == claims);
	releases++;
	return true;
}

int main(int argc, char **argv)
{
	assert(argc == 2 || argc == 3);
	subsystem++;
	assert(module_init() != 0);
	subsystem--;
	card.subclass = 0;
	assert(module_init() != 0);
	card.subclass = 0x80;
	duplicate = true;
	assert(module_init() != 0);
	duplicate = false;
	card.command = 0;
	assert(module_init() != 0 && claims == 0);
	card.command = 2;
	map_failed = true;
	assert(module_init() != 0 && releases == 1 && unmaps == 0);
	map_failed = false;
	assert(module_init() == 0 && releases == 2 && unmaps == 1);
	assert(!strstr(log_text, "HW_REV="));
	assert(requests == 1 && strstr(log_text, "invalid or unsupported"));
	csr[0x28 / 4] = UINT32_MAX;
	assert(module_init() != 0 && releases == 3 && unmaps == 2 && requests == 1);

	csr[0x28 / 4] = 0x460;
	FILE *file = fopen(argv[1], "rb");
	assert(file && fseek(file, 0, SEEK_END) == 0);
	long length = ftell(file);
	assert(length > 0);
	rewind(file);
	image_size = (size_t)length;
	image = malloc(image_size);
	assert(image && fread(image, 1, image_size, file) == image_size);
	fclose(file);
	bootargs = "verbose";
	assert(module_init() == 0 && strstr(log_text, "DMA unavailable"));
	assert(strstr(log_text, "HW_REV=0x00000460 HW_RF_ID=0x0010a100"));
	assert(strstr(log_text, "firmware API "));
	bootargs = "";
	struct dma_boot_contract contract = {
		.requested_revision_honored = true,
		.loaded_base_revision = DMA_REQUIRED_LIMINE_BASE_REVISION
	};
	assert(dma_init(&contract));
	for (fail_at = 0; fail_at < 6; fail_at++) {
		assert(module_init() == 0 && strstr(log_text, "could not prepare"));
		assert(!live && next == 4096 && releases == claims);
	}
	assert(module_init() == 0 && strstr(log_text, "context v2 prepared and released"));
	assert(!live && next == 4096 && releases == claims);
	bootargs = "no-iwl-selfload iwl-selfload-extra";
	assert(module_init() == 0 && !writable_maps && !command_writes);
	csr[0] = 0x00880000;
	csr[0x024 / 4] = 0x09000000;
	bootargs = "quiet\tiwl-selfload debug";
	assert(module_init() == 0 && strstr(log_text, "controller setup failed at MAC ready timeout HW_IF="));
	assert(writable_maps == 1 && command_writes == 2 && command == 0x402);
	assert(!csr[0x118 / 4] && !live && releases == claims);
	simulate_boot = true;
	assert(module_init() == 0 && strstr(log_text, "firmware ALIVE "));
	assert(strstr(log_text, "ECHO_CMD response verified"));
	assert(writable_maps == 2 && command_writes == 5 && command == 0x402);
	assert(!live && next == 4096 && releases == claims);
	csr[0] = 0;
	csr[0x024 / 4] = 0;
	csr[0x460 / 4] = 0;
	omit_echo_reply = true;
	assert(module_init() == 0 && strstr(log_text, "ECHO_CMD response timeout"));
	assert(writable_maps == 3 && command_writes == 8 && command == 0x402);
	assert(!live && next == 4096 && releases == claims);
	bootargs = "quiet iwl-scan";
	for (mode = SCAN; mode <= FW_ASSERT; mode++) {
		csr[0] = csr[0x024/4] = csr[0x460/4] = 0;
		csr[0x444/4] = csr[0x44c/4] = 0;
		submitted = 0;
		assert(module_init() == 0);
		assert(!live && next == 4096 && releases == claims && command == 0x402);
		assert(!!strstr(log_text, "passive scan complete") == (mode == SCAN));
		if (mode == SCAN) {
			assert(submitted == 6 && strstr(log_text, "NVM version=42"));
			assert(strstr(log_text, "direct CNVI=0x00080930 scratch MAC=0x00000461"));
			assert(strstr(log_text, "BSSIDs=1"));
			assert(strstr(log_text, "02:00:00:00:00:00 ch=6 RSSI=-54 dBm SSID=lab?"));
		} else if (mode == NO_ALIVE || mode == FW_ASSERT) {
			assert(!submitted && strstr(log_text, "controller or firmware reported an error"));
			assert(strstr(log_text, "ROM_STATE=") && strstr(log_text, "FSEQ_ERR="));
			assert(strstr(log_text, mode == FW_ASSERT ?
			    "UMAC error_id=0x20000088 NMI_INTERRUPT_PREG" : "no valid firmware error table"));
			assert(strstr(log_text, "INT=0x00000022 IML_RESP=0x00000001"));
			assert(strstr(log_text, "MSIX_HW=0x00000022 BZ_SW_ERR stage=0x00000007"));
			assert(strstr(log_text, "RX posted=0 head=0") && !csr[0x460/4]);
		} else if (mode == BAD_NVM) {
			assert(submitted == 3 && strstr(log_text, "NVM read or validation failed"));
		} else if (mode == KILLED || mode == WRONG_SKU) {
			assert(!submitted && csr[0x444/4] != 0x03d05c04);
			assert(strstr(log_text, mode == KILLED ? "RF kill" : "incompatible PNVM"));
		} else {
			assert(submitted == 6 && strstr(log_text, "passive scan failed"));
			assert(!!strstr(log_text, "timeout") == (mode == NO_DONE));
		}
	}
	// a failed direct read must never fall back to taking WFPM ownership
	const uint32_t invalid[] = {0, UINT32_MAX, 0xa5a5a5a1U, 0x00df10ffU};
	for (unsigned int i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		csr[0] = csr[0x024/4] = csr[0x444/4] = csr[0x44c/4] = 0;
		csr[0x450/4] = invalid[i];
		unsigned int writes = command_writes;
		assert(module_init() == 0 && strstr(log_text, "failed at CNVi stepping"));
		assert(!csr[0x444/4] && !csr[0x44c/4] && !csr[0x118/4]);
		assert(command_writes == writes + 2 && command == 0x402);
		assert(!live && next == 4096 && releases == claims);
	}
	secure = argc == 3;
	if (secure) {
		if (!strcmp(argv[2],"tx-timeout")) auth_failure=WLAN_MGMT_TX_TIMEOUT;
		else if (!strcmp(argv[2],"tx-failed")) auth_failure=WLAN_MGMT_TX_FAILED;
		else if (!strcmp(argv[2],"rejected")) auth_failure=WLAN_MGMT_REJECTED;
		else if (!strcmp(argv[2],"no-response")) auth_failure=WLAN_MGMT_NO_RESPONSE;
		else if (!strcmp(argv[2],"session-timeout")) auth_failure=WLAN_MGMT_SESSION_TIMEOUT;
		else if (!strcmp(argv[2],"session-denied")) auth_failure=WLAN_MGMT_SESSION_DENIED;
		else if (!strcmp(argv[2],"mcc-149")) profile=MCC_149;
		else if (!strcmp(argv[2],"mcc-fallback")) profile=MCC_FALLBACK;
		else if (!strcmp(argv[2],"mcc-denied")) profile=MCC_DENIED;
		else if (!strcmp(argv[2],"mcc-truncated")) profile=MCC_TRUNCATED;
		else if (!strcmp(argv[2],"wrong-queue")) {
			auth_failure=WLAN_MGMT_TX_TIMEOUT;
			mismatch=true;
		} else assert(!strcmp(argv[2],"wpa2"));
	}
	if (profile) station_channel=profile==MCC_FALLBACK ? 9 : 149;
	bootargs="iwl-wlan";
	mode=SCAN;
	submitted=0;
	csr[0]=csr[0x024/4]=csr[0x460/4]=csr[0x444/4]=csr[0x44c/4]=0;
	csr[0x450/4]=0x80930;
	csr[0x38/4]=0x02112233;
	csr[0x3c/4]=0x4455;
	assert(module_init()==0 && control && live==6 && command==0x406);
	assert(module_prepare_unload()!=0 && !net_device_link_up(wlan));
	assert(!strcmp(wlan->name,"wlan0") && wlan->mac_address[5]==0x55);
	struct wlan_request req={.action=WLAN_CONNECT,.length=4,.ssid="lab\n"};
	struct wlan_status out={0};
	if (profile) {
		control(&(struct wlan_request){0},&out);
		assert(!out.result && out.count==2 && mcc_requests==2 && submitted==8);
		assert(!memcmp(out.channels.country,"US",2));
		assert(out.aps[0].channel==9 && out.aps[1].channel==149);
		assert(out.channels.restricted[0]==(profile==MCC_DENIED ? 3 :
		    profile==MCC_FALLBACK ? 2 : 0));
		out=(struct wlan_status){0};
	}
	if (secure) {
		req.security=WLAN_PSK;
		assert(PKCS5_PBKDF2_HMAC_SHA1("password",8,req.ssid,4,4096,32,pmk));
		memcpy(req.pmk,pmk,32);
	}
	control(&req,&out);
	if (profile) {
		assert(mcc_requests==3 && out.current.channel==station_channel);
		if (profile==MCC_DENIED || profile==MCC_TRUNCATED) {
			assert(out.result==WLAN_RESTRICTED && out.state==WLAN_IDLE);
			assert(!out.last_command && !out.mgmt_failure && !key_step && submitted==9);
			assert(out.channels.restricted[0]==3);
			if (profile==MCC_DENIED)
				assert(out.channels.reason==WLAN_CH_PASSIVE && out.channels.flags==1);
			else
				assert(out.channels.reason==WLAN_CH_PENDING && !out.channels.country[0]);
			free(image);
			return 0;
		}
	}
	if (auth_failure) {
		if (auth_failure==WLAN_MGMT_SESSION_TIMEOUT || auth_failure==WLAN_MGMT_SESSION_DENIED)
			assert(out.result==WLAN_CONFIG_ERROR && out.last_command==0x305 && !protected_session);
		else assert(out.result==WLAN_AUTH_ERROR && out.last_command==0x1c);
		if (auth_failure==WLAN_MGMT_TX_TIMEOUT) {
			assert(out.trace.queue==1 && out.trace.next==1 && out.trace.events==mismatch);
			if (mismatch) assert(out.trace.reported_queue==2 && out.trace.reported_next==1);
		}
		assert(out.mgmt_failure==auth_failure && out.current.channel==6);
		assert(out.mgmt_status==(auth_failure==WLAN_MGMT_REJECTED ? 13 :
		    auth_failure==WLAN_MGMT_TX_FAILED ? 0x83 :
		    auth_failure==WLAN_MGMT_NO_RESPONSE ? 1 : 0));
		assert(out.state==(auth_failure==WLAN_MGMT_TX_TIMEOUT ? WLAN_FAULT : WLAN_IDLE));
		free(image);
		return 0;
	}
	assert(!protected_session);
	assert(!out.result && out.state==WLAN_JOINED && net_device_link_up(wlan));
	if (!secure) {
		struct netbuf_ref ref;
		assert(netbuf_alloc(NETBUF_OWNER_CORE,&ref));
		uint8_t *eth=netbuf_data(ref,NETBUF_OWNER_CORE);
		memcpy(eth+6,wlan->mac_address,6);
		eth[12]=8; eth[14]=42;
		assert(netbuf_set_length(ref,NETBUF_OWNER_CORE,18));
		assert(net_device_transmit(wlan,ref)==0 && net_device_wait_transmit(wlan,ref,1)==0);
		assert(netbuf_release(ref,NETBUF_OWNER_CORE));
		size_t count;
		assert(!net_device_receive(wlan,1,&ref,1,&count) && count==1);
		assert(netbuf_data(ref,NETBUF_OWNER_CORE)[14]==42 && netbuf_release(ref,NETBUF_OWNER_CORE));
	}
	check_dhcp();
	req.action=WLAN_DISCONNECT;
	control(&req,&out);
	assert(!out.result && out.state==WLAN_IDLE && !net_device_link_up(wlan));
	req.action=WLAN_SCAN;
	control(&req,&out);
	assert(!out.result && !out.count);
	// only the open profile includes the preliminary netbuf loopback
	assert(out.rx == offers + acks + (secure ? 0U : 1U));
	assert(out.tx >= out.rx);
	free(image);
}
