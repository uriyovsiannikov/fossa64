#include "scan.h"
#include "station.h"
#include "transport.h"
#include "kernel/driver_api.h"
#include "kernel/timer.h"

enum command {
	PNVM_DONE = 0x0cfe, INIT_EXT = 0x0203, PHY_CFG = 0x016a,
	INIT_DONE = 0x0004, GET_NVM = 0x0c02, TX_ANT = 0x0198,
	SCAN_CFG = 0x010c, SCAN_REQ = 0x010d, SCAN_DONE = 0x000f,
	RX_MPDU = 0x00c1, FW_ERROR = 0x0002
};

// the module claims exactly one PCI function. keep DMA snapshots and
// the result set off the kernel stack
static struct iwl_transport io;
static struct iwl_scan results;
static struct iwl_nvm nvm;
static uint8_t request[IWL_SCAN_BYTES];
static uint8_t pending_mcc[3];

static uint32_t
read_le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool
iwl_mcc_event(bool joined)
{
	const uint8_t *p = io.packet + 4;
	if (!nvm.mcc_supported || !(io.packet[3] & 0x80) ||
	    !iwl_mcc_notice(p, io.length) || (joined && p[2] == 5))
		return false;
	// wait for the in flight command to finish before replying to CHUB
	for (unsigned int i = 0; i < sizeof(pending_mcc); i++)
		pending_mcc[i] = p[i];
	nvm.country[0] = nvm.country[1] = 0;
	return true;
}

static bool
exchange(const struct iwl_radio_config *cfg, unsigned int cmd,
    const void *payload, size_t length)
{
	bool ack = cmd == PNVM_DONE;
	unsigned int seq = io.next & 255U;
	if (!ack && !iwl_send(&io, cmd >> 8, cmd & 255, payload, length))
		return false;
	unsigned int event = cmd == PHY_CFG ? INIT_DONE :
	    cmd == SCAN_REQ ? SCAN_DONE : cmd == PNVM_DONE ? PNVM_DONE : 0;
	uint64_t limit = cmd == SCAN_REQ ? 10000000000ULL : 2000000000ULL;
	uint64_t start = timer_monotonic_ns();
	for (unsigned int i = 0; i < 100000000U; i++) {
		if (timer_monotonic_ns() - start >= limit)
			break;
		enum iwl_rx_result status = iwl_receive(&io);
		if (status == IWL_RX_PENDING) {
			__asm__ volatile ("pause" : : : "memory");
			continue;
		}
		if (status != IWL_RX_OK) {
			klog("iwlprobe: invalid RX, controller error or RF kill\n");
			return false;
		}
		unsigned int id = io.packet[0] | io.packet[1] << 8;
		unsigned int sequence = io.packet[2] | io.packet[3] << 8;
		const uint8_t *data = io.packet + 4;
		if (id == FW_ERROR)
			return false;
		if (event && id == event) {
			if (event == PNVM_DONE && (io.length != 4 || read_le32(data)))
				return false;
			if (event == SCAN_DONE && (io.length != 16 ||
			    read_le32(data) != IWL_SCAN_UID || data[6] != 1))
				return false;
			event = 0;
		} else if (id == RX_MPDU && event == SCAN_DONE) {
			iwl_collect_mpdu(&results, &nvm, data, io.length);
		} else if (id == IWL_MCC_CHUB) {
			iwl_mcc_event(false);
		} else if (!ack && sequence == seq && iwl_ack(&io, id, sequence)) {
			if (cmd == GET_NVM && !iwl_decode_nvm(cfg, data, io.length, &nvm))
				return false;
			ack = true;
		}
		if (ack && !event)
			return true;
	}
	klog("iwlprobe: firmware command or notification timeout\n");
	return false;
}

bool
iwl_refresh_mcc(void)
{
	if (!nvm.mcc_supported)
		return true;
	nvm.country[0] = nvm.country[1] = 0;
	// ZZ with GET_CURRENT asks the device for its own profile. only a
	// firmware notification can supply a specific country and source
	for (unsigned int attempt = 0; attempt < 3; attempt++) {
		uint8_t cmd[IWL_MCC_BYTES] = {'Z', 'Z', 0x10};
		bool update = pending_mcc[2] != 0;
		if (update) {
			for (unsigned int i = 0; i < sizeof(pending_mcc); i++)
				cmd[i] = pending_mcc[i];
			pending_mcc[2] = 0;
		}
		if (!exchange(NULL, IWL_MCC_UPDATE, cmd, sizeof(cmd)))
			return false;
		if (pending_mcc[2])
			continue;
		if (iwl_mcc_response(&nvm, io.packet + 4, io.length))
			return true;
		// a lower priority source can be rejected. read back the
		// current profile once, leaving only passive scans on failure
		if (!update)
			break;
	}
	return true;
}

static void
log_results(void)
{
	klog("iwlprobe: passive scan complete, BSSIDs=");
	klog_u64(results.count);
	klog("\n");
	for (unsigned int i = 0; i < results.count; i++) {
		const struct iwl_network *ap = &results.networks[i];
		const char *hex = "0123456789abcdef";
		char address[18], name[33];
		for (unsigned int j = 0; j < 6; j++) {
			address[3*j] = hex[ap->bssid[j] >> 4];
			address[3*j+1] = hex[ap->bssid[j] & 15];
			address[3*j+2] = j == 5 ? 0 : ':';
		}
		for (unsigned int j = 0; j < ap->length; j++) {
			uint8_t c = ap->ssid[j];
			name[j] = c >= 32 && c < 127 ? c : '?';
		}
		name[ap->length] = 0;
		klog("iwlprobe: ");
		klog(address);
		klog(" ch=");
		klog_u64(ap->channel);
		if (ap->energy) {
			klog(" RSSI=-");
			klog_u64(ap->energy);
			klog(" dBm");
		}
		klog(" SSID=");
		klog(ap->length ? name : "<hidden>");
		klog("\n");
	}
}

bool iwl_scan_once(struct iwl_boot *boot, volatile uint32_t *bar,
    const struct iwl_context *ctx, const struct iwl_alive *alive,
    const struct iwl_radio_config *cfg, bool persist)
{
	results.count = 0;
	nvm.mcc_supported = false;
	pending_mcc[2] = 0;
	if (!iwl_transport_open(&io, boot, bar)) {
		klog("iwlprobe: scan unavailable, check RF kill and MAC status\n");
		return false;
	}
	if (alive->sku[0] || alive->sku[1] || alive->sku[2]) {
		if (!cfg->fragmented_pnvm || !iwl_publish_pnvm(ctx, alive->sku)) {
			klog("iwlprobe: missing or incompatible PNVM for ALIVE SKU\n");
			return false;
		}
		// BZ UMAC peripheral write, UREG_DOORBELL_TO_ISR6_PNVM
		bar[0x444/4] = 0x03d05c04U;
		bar[0x44c/4] = 1U << 20;
		if (!exchange(cfg, PNVM_DONE, NULL, 0)) {
			klog("iwlprobe: PNVM initialization failed\n");
			return false;
		}
	}
	const uint32_t flags = 4, zero = 0;
	const uint32_t phy[7] = {cfg->phy, cfg->flow, cfg->event};
	if (!exchange(cfg, INIT_EXT, &flags, sizeof(flags)) ||
	    !exchange(cfg, PHY_CFG, phy, sizeof(phy))) {
		klog("iwlprobe: PHY initialization failed\n");
		return false;
	}
	if (!exchange(cfg, GET_NVM, &zero, sizeof(zero))) {
		klog("iwlprobe: NVM read or validation failed\n");
		return false;
	}
	if (!persist)
		nvm.mcc_supported = false;
	klog("iwlprobe: NVM version=");
	klog_u64(nvm.version);
	klog(" TX mask=");
	klog_u64(nvm.tx);
	klog(" RX mask=");
	klog_u64(nvm.rx);
	klog(" channels=");
	klog_u64(nvm.count);
	klog("\n");
	const uint32_t tx = nvm.tx, chains[3] = {0, nvm.tx, nvm.rx};
	if (!exchange(cfg, TX_ANT, &tx, sizeof(tx)) ||
	    !exchange(cfg, SCAN_CFG, chains, sizeof(chains))) {
		klog("iwlprobe: antenna or scan configuration failed\n");
		return false;
	}
	unsigned int last_cmd;
	if (!iwl_rescan(&last_cmd)) {
		klog(last_cmd == IWL_MCC_UPDATE ? "iwlprobe: MCC query failed\n" :
		    "iwlprobe: passive scan failed\n");
		return false;
	}
	if (!persist)
		log_results();
	return persist && iwl_station_start(&io, &results, &nvm);
}

bool iwl_rescan(unsigned int *last_cmd)
{
	results.count = 0;
	*last_cmd = IWL_MCC_UPDATE;
	if (!iwl_refresh_mcc())
		return false;
	*last_cmd = SCAN_REQ;
	if (!iwl_passive_request(&nvm, request, sizeof(request)) ||
	    !exchange(NULL, SCAN_REQ, request, sizeof(request))) {
		results.count = 0;
		return false;
	}
	if (pending_mcc[2]) {
		*last_cmd = IWL_MCC_UPDATE;
		return iwl_refresh_mcc();
	}
	return true;
}
