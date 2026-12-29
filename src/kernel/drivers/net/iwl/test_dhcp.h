// minimal access point and DHCP peer for the polled BZ controller fixture.
// the actual CycloneTCP client, network port and iwl net_device run unchanged
#include "kernel/cyclone_net.h"
#include "kernel/heap.h"

void *kheap_alloc(size_t size) { return malloc(size); }
bool kheap_free(void *p) { free(p); return true; }

static bool serve_dhcp;
static unsigned int offers, acks;

static void dhcp_reply(struct iwl_queue_memory *q, const uint8_t *frame, size_t size)
{
	uint8_t decoded[2048];
	if (secure) {
		assert(size >= 48 && size <= sizeof(decoded));
		peer_ccmp(decoded,frame,size-40,false);
		frame = decoded;
		size -= 16;
	}
	if (size < 32 || frame[31] != 0) return; // skip ARP probes
	const uint8_t *ip = frame + 32;
	assert(size >= 32 + 28 + 243 && ip[0] == 0x45 && ip[9] == 17);
	assert(ip[21] == 68 && ip[23] == 67);
	const uint8_t *request = ip + 28;
	assert(request[0] == 1 && !memcmp(request + 28, wlan->mac_address, 6));
	assert(request[240] == 53 && request[241] == 1);
	bool discover = request[242] == 1;
	if (discover) offers++;
	else {
		assert(request[242] == 3 && offers);
		acks++;
	}
	// deliver BOOTREPLY as a FromDS broadcast, no UDP checksum on IPv4
	uint8_t *desc = reply(q, 0xc1, 0x8000, 64 + 360 + (secure ? 16 : 0));
	desc[0] = (secure ? 376 : 360) & 255;
	desc[1] = 360 >> 8;
	desc[12] = 3;
	desc[42] = station_channel;
	uint8_t *h = desc + 64;
	h[0] = 8; h[1] = 2;
	memset(h + 4, 255, 6);
	h[10] = h[16] = 2;
	memcpy(h + 24, frame + 24, 8);
	uint8_t *out = h + 32;
	uint8_t header[28] = {0x45,0,1,72,0,0,0,0,64,17,0,0,
	    192,0,2,1,255,255,255,255,0,67,0,68,1,52,0,0};
	memcpy(out, header, sizeof(header));
	unsigned int sum = 0;
	for (unsigned int i = 0; i < 20; i += 2)
		sum += out[i]*256 + out[i+1];
	while (sum >> 16) sum = (sum & 65535) + (sum >> 16);
	out[10] = (~sum) >> 8; out[11] = ~sum;
	uint8_t *response = out + 28;
	memcpy(response, request, 240);
	response[0] = 2;
	memcpy(response + 16, (uint8_t[]){192,0,2,42}, 4);
	uint8_t options[] = {53,1,discover ? 2 : 5, 54,4,192,0,2,1,
	    51,4,0,0,14,16, 1,4,255,255,255,0, 3,4,192,0,2,1,
	    6,4,192,0,2,53, 255};
	memcpy(response + 240, options, sizeof(options));
	if (secure) {
		uint8_t raw[360];
		memcpy(raw,h,360);
		peer_ccmp(h,raw,336,true);
	}
}

static void check_dhcp(void)
{
	uint8_t addr[4], mask[4], router[4], dns[4];
	serve_dhcp = true;
	assert(cyclone_net_init(wlan));
	assert(!strcmp(cyclone_net_device_name(), "wlan0"));
	for (unsigned int i = 0; i < 4000; i++) {
		cyclone_net_poll(16);
		if (cyclone_net_ipv4_config(addr, mask, router)) break;
	}
	assert(offers && acks && cyclone_net_link_up());
	assert(cyclone_net_ipv4_config(addr, mask, router));
	assert(!memcmp(addr, (uint8_t[]){192,0,2,42}, 4));
	assert(!memcmp(mask, (uint8_t[]){255,255,255,0}, 4));
	assert(!memcmp(router, (uint8_t[]){192,0,2,1}, 4));
	assert(cyclone_net_dns_server(dns) && !memcmp(dns, (uint8_t[]){192,0,2,53}, 4));
	if (secure) assert(key_step==4 && sta_pn>=2 && ap_pn>=2);
	printf("wlan0 (%s): ",secure ? "WPA2-CCMP" : "open");
	puts(" CycloneTCP DHCP lease, netmask, gateway and DNS verified");
}
