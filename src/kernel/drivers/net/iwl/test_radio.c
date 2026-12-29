#include <assert.h>
#include <string.h>
#include "radio.h"

static void test_channel_policy(void)
{
	struct iwl_nvm n = {
		.count = 5, .channels = {9, 14, 36, 52, 149},
		.flags = {9, 9, 1, 25, 5}
	};
	assert(iwl_channel_policy(&n, 9, NULL) == WLAN_CH_OK);
	assert(iwl_channel_policy(&n, 13, NULL) == WLAN_CH_DISABLED);
	assert(iwl_channel_policy(&n, 14, NULL) == WLAN_CH_UNSUPPORTED);
	assert(iwl_channel_policy(&n, 36, NULL) == WLAN_CH_PASSIVE);
	assert(iwl_channel_policy(&n, 52, NULL) == WLAN_CH_RADAR);
	assert(iwl_channel_policy(&n, 149, NULL) == WLAN_CH_PASSIVE);
}

static void test_mcc(struct iwl_radio_config cfg)
{
	struct iwl_nvm n;
	uint8_t data[IWL_NVM_BYTES] = {[8]=3, [12]=1, [16]=3, [20]=1, [24]=51,
	    [28 + 8*4]=9, [28 + 13*4]=1, [28 + 18*4]=1, [28 + 42*4]=1};
	uint8_t profile[20 + 51*4] = {[4]='S', [5]='U', [16]=51,
	    [20 + 8*4]=9, [20 + 13*4]=9, [20 + 18*4]=25, [20 + 42*4]=5};
	assert(iwl_decode_nvm(&cfg, data, sizeof(data), &n) && !n.mcc_supported);
	assert(iwl_channel_policy(&n, 9, NULL) == WLAN_CH_UNSUPPORTED);
	assert(!iwl_mcc_response(&n, profile, sizeof(profile)));
	cfg.lar = true;
	cfg.mcc_cmd = cfg.mcc_notice = 1;
	cfg.mcc_response = 5;
	assert(iwl_decode_nvm(&cfg, data, sizeof(data), &n) && n.mcc_supported);
	assert(n.count == 4 && n.channels[3] == 149 && n.index[3] == 42);
	assert(iwl_channel_policy(&n, 9, NULL) == WLAN_CH_PENDING);
	for (size_t len = 0; len < sizeof(profile); len++)
		assert(!iwl_mcc_response(&n, profile, len));
	assert(iwl_mcc_response(&n, profile, sizeof(profile)));
	assert(!memcmp(n.country, "US", 2));
	assert(iwl_channel_policy(&n, 9, NULL) == WLAN_CH_OK);
	assert(iwl_channel_policy(&n, 14, NULL) == WLAN_CH_UNSUPPORTED);
	assert(iwl_channel_policy(&n, 52, NULL) == WLAN_CH_RADAR);
	assert(iwl_channel_policy(&n, 149, NULL) == WLAN_CH_OK);
	assert(iwl_channel_policy(&n, 36, NULL) == WLAN_CH_DISABLED);
	struct iwl_nvm saved = n;
	profile[0] = 4;
	assert(!iwl_mcc_response(&n, profile, sizeof(profile)));
	profile[0] = 1;
	profile[4] = 27;
	assert(!iwl_mcc_response(&n, profile, sizeof(profile)));
	profile[4] = profile[5] = 0;
	profile[19] = 0x40;
	assert(!iwl_mcc_response(&n, profile, sizeof(profile)));
	assert(!memcmp(&saved, &n, sizeof(n)));
	profile[19] = 0;
	profile[16] = 14;
	assert(iwl_mcc_response(&n, profile, 20 + 14*4));
	assert(!memcmp(n.country, "00", 2));
	assert(iwl_channel_policy(&n, 149, NULL) == WLAN_CH_DISABLED);
	uint8_t notice[] = {'S','U',5,0};
	assert(iwl_mcc_notice(notice, 4));
	assert(!iwl_mcc_notice(notice, 3));
	notice[2] = 9;
	assert(!iwl_mcc_notice(notice, 4));
	notice[2] = 5;
	notice[1] = 0;
	assert(!iwl_mcc_notice(notice, 4));
}

int main(void)
{
	test_channel_policy();
	struct iwl_radio_config cfg = {
		.phy = 0x330018, .calibrated = true, .nvm = 4, .phy_cmd = 3,
		.scan_req = 17, .scan_cfg = 5, .mpdu = 5, .complete = 1
	};
	test_mcc(cfg);
	struct iwl_nvm n;
	uint8_t data[IWL_NVM_BYTES] = {[4]=7, [8]=3, [12]=1, [16]=3, [20]=1,
	    [24]=51, [28]=1, [48]=1, [84]=1, [88]=2};
	assert(!iwl_decode_nvm(&cfg,data,sizeof(data)-1,&n));
	data[24] = 111;
	assert(!iwl_decode_nvm(&cfg,data,sizeof(data),&n));
	data[24] = 51;
	assert(iwl_decode_nvm(&cfg,data,sizeof(data),&n));
	assert(n.tx == 1 && n.rx == 3 && n.version == 7 && n.lar && n.count == 3);
	assert(n.index[0] == 0 && n.index[1] == 5 && n.index[2] == 14);
	uint8_t request[IWL_SCAN_BYTES];
	assert(iwl_passive_request(&n,request,sizeof(request)));
	assert(request[9] == 8 && request[45] == 3 && request[51] == 64);
	assert(request[52] == 1 && request[60] == 6 && request[67] == 0 &&
	    request[68] == 36 && request[586] == 1);
	struct iwl_scan scan = {0};
	uint8_t frame[105] = {[0]=41, [12]=3, [40]=58, [41]=41, [42]=6,
	    [64]=0x80, [80]=2, [101]=3, [102]='a', 'p', '1'};
	for (size_t i = 0; i < sizeof(frame); i++)
		iwl_collect_mpdu(&scan,&n,frame,i);
	assert(!scan.count);
	iwl_collect_mpdu(&scan,&n,frame,sizeof(frame));
	assert(scan.count == 1 && scan.networks[0].energy == 41);
	frame[64] = 0x50;
	frame[0] = 38;
	frame[101] = 0;
	iwl_collect_mpdu(&scan,&n,frame,sizeof(frame));
	assert(scan.count == 1 && !memcmp(scan.networks[0].ssid,"ap1",3));
	frame[80] = 4;
	frame[101] = 33;
	iwl_collect_mpdu(&scan,&n,frame,sizeof(frame));
	frame[101] = 0;
	frame[12] = 2;
	iwl_collect_mpdu(&scan,&n,frame,sizeof(frame));
	assert(scan.count == 1);
	// a beacon from channel 10, heard while scanning channel 9
	struct iwl_nvm overlap = {.count=2, .channels={9,10}};
	uint8_t beacon[132] = {[0]=44, [12]=3, [42]=9, [64]=0x80,
	    [80]=2, [101]=3, [102]='a','p','1',3,1,10,61,22,10};
	scan.count = 0;
	iwl_collect_mpdu(&scan,&overlap,beacon,sizeof(beacon));
	assert(scan.count == 1 && scan.networks[0].channel == 10);
	beacon[0] = 68;
	beacon[107] = 9;
	iwl_collect_mpdu(&scan,&overlap,beacon,sizeof(beacon));
	assert(scan.networks[0].channel == 10);
	beacon[107] = 10;
	overlap.count = 1;
	scan.count = 0;
	iwl_collect_mpdu(&scan,&overlap,beacon,sizeof(beacon));
	assert(!scan.count);
	overlap.count = 2;
	beacon[105] = 99; // HT Operation only
	iwl_collect_mpdu(&scan,&overlap,beacon,sizeof(beacon));
	assert(scan.count == 1 && scan.networks[0].channel == 10);
	return 0;
}
