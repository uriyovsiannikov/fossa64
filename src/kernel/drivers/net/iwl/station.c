#include "station.h"
#include "wpa.h"
#include "kernel/driver_api.h"
#include "kernel/rdseed.h"
#include "kernel/timer.h"
#include <string.h>

// BZ-HR API 100, a single non MLO infrastructure link. all commands,
// RX and TX completions share the same polled completion ring
enum { PHY=0x108, MAC=0x308, LINK=0x309, STA=0x30a, REMOVE_STA=0x30c,
       SCD=0x517, TX=0x1c, MPDU=0xc1 };
enum { ADD=1, MODIFY, REMOVE };
enum { MGMT, DATA };
enum { SESSION_CMD=0x305, SESSION_NOTIF=0x3fb };
static enum { SESSION_IDLE, SESSION_WAIT, SESSION_ACTIVE, SESSION_FAILED } session;
static struct wlan_tx_trace trace;
static struct iwl_transport *io;
static struct iwl_scan *scan;
static const struct iwl_nvm *nvm;
static struct net_device dev;
static struct iwl_network ap;
static struct wpa_keys keys;
static uint8_t busy;
static unsigned int state, last_cmd, sequence, aid;
static uint16_t response_status, tx_status, mgmt_failure;
static bool authenticated, rejected, lost;
static uint64_t tx_count, rx_count, last_seen;
static struct tx_queue { uint16_t number, next; } queues[2];
static uint8_t frame[2048], plain[2048], payload[2048];
static const uint8_t snap[] = {170,170,3,0,0,0};
static uint8_t eapol[WPA_MAX_KEY], reply[WPA_MAX_KEY];
static size_t eapol_size;
static struct {
	uint8_t bytes[NETBUF_CAPACITY];
	size_t length;
} fifo[16];
static unsigned int read_pos, queued;

static unsigned int le16(const uint8_t *p) { return p[0] | p[1]<<8; }
static void put16(uint8_t *p, unsigned int v) { p[0]=v; p[1]=v>>8; }

static void receive_frame(const uint8_t *p, size_t n)
{
	if (!ap.channel || n<64 || p[42]!=ap.channel || (p[12]&3)!=3 || (p[3]&64)) return;
	size_t len=le16(p), trailer=(p[2]>>4)*2;
	if (len>n-64 || len<24+trailer) return;
	len-=trailer;
	const uint8_t *h=p+64;
	if (memcmp(h+10,ap.bssid,6) || (h[1]&4) || (h[22]&15)) return;
	bool group=h[4]&1;
	if (!group && memcmp(h+4,dev.mac_address,6)) return;
	if (!(h[1]&3)) {
		if (memcmp(h+16,ap.bssid,6) || (h[1]&64)) return;
		if (h[0]==0x80 && len>=36) last_seen=timer_monotonic_ns();
		if ((h[0]==0xc0 || h[0]==0xa0) && len>=26) lost=true;
		if (group || len<30 || (p[3]&32)) return;
		if (h[0]==0xb0 && !le16(h+24) && le16(h+26)==2) {
			response_status=le16(h+28);
			rejected=response_status!=0;
			authenticated=!rejected;
		} else if (h[0]==0x10 && authenticated) {
			response_status=le16(h+26);
			rejected=response_status!=0;
			if (!rejected) aid=le16(h+28)&0x3fff;
		}
		return;
	}
	if (!aid || (h[1]&3)!=2 || (h[0]!=8 && h[0]!=0x88)) return;
	size_t hdr=h[0]==8 ? 24 : 26;
	if (len<hdr || (hdr==26 && ((h[24]&128) || (h[1]&128)))) return;
	if (p[3]&32) hdr+=2;
	if (len<hdr+8 || len-hdr>sizeof(plain)) return;
	const uint8_t *body=h+hdr;
	len-=hdr;
	bool protected=h[1]&64;
	if (protected) {
		if (!wpa_decrypt(&keys,h,body,len,plain)) return;
		body=plain;
		len-=16;
	}
	if (len<8 || memcmp(body,snap,6)) return;
	if (body[6]==0x88 && body[7]==0x8e) {
		if (ap.security!=WLAN_PSK || group || memcmp(h+16,ap.bssid,6) ||
		    len<12 || eapol_size || (keys.installed && !protected)) return;
		size_t bytes=4+body[10]*256+body[11];
		if (bytes<=len-8 && bytes<=sizeof(eapol)) {
			memcpy(eapol,body+8,bytes);
			eapol_size=bytes;
		}
		return;
	}
	if (state!=WLAN_JOINED || protected!=(ap.security==WLAN_PSK) ||
	    len+6>NETBUF_CAPACITY-NETBUF_HEADROOM || queued==16 ||
	    !memcmp(h+16,dev.mac_address,6)) return;
	unsigned int i=(read_pos+queued++)%16;
	memcpy(fifo[i].bytes,h+4,6);
	memcpy(fifo[i].bytes+6,h+16,6);
	memcpy(fifo[i].bytes+12,body+6,len-6);
	fifo[i].length=len+6;
	rx_count++;
	last_seen=timer_monotonic_ns();
}

// report the first failing command before teardown can overwrite it
static void fault(void)
{
	if (state == WLAN_FAULT) return;
	state = WLAN_FAULT;
	klog("iwlprobe: wlan0 fault");
	static const char *const labels[] = {" cmd=", " GP=", " INT=", " MSIX_HW=", " RX="};
	uint32_t values[] = {last_cmd, io->bar[0x24/4], io->bar[0x08/4],
	    io->bar[BZ_MSIX_HW_CAUSE/4], io->boot->rx->rx_head};
	for (unsigned int i = 0; i < 5; i++) {
		char hex[] = "0x00000000";
		for (unsigned int j = 0; j < 8; j++)
			hex[9-j] = "0123456789abcdef"[(values[i] >> (4*j)) & 15];
		klog(labels[i]);
		klog(hex);
	}
	klog("\n");
}

// never reuse an unacknowledged DMA slot after a timeout
static int poll_event(void)
{
	if (state==WLAN_FAULT) return -1;
	enum iwl_rx_result r=iwl_receive(io);
	if (io->bar[BZ_MSIX_HW_CAUSE/4] & BZ_SW_ERROR) {
		fault();
		return -1;
	}
	if (r==IWL_RX_PENDING) return 0;
	if (r!=IWL_RX_OK || le16(io->packet)==2) {
		fault();
		return -1;
	}
	int id=le16(io->packet);
	if (id==IWL_MCC_CHUB && iwl_mcc_event(state==WLAN_JOINED) && ap.channel)
		lost=true;
	// SESSION_PROTECTION_NOTIFICATION v2/v3 can precede the command ACK.
	// the only configured link and the association profile both have ID 0
	if (id==SESSION_NOTIF && io->length==16 && session!=SESSION_IDLE) {
		uint32_t n[4];
		memcpy(n,io->packet+4,sizeof(n));
		if (!n[0] && !n[3])
			session=n[1]==1 && n[2]==1 ? SESSION_ACTIVE : SESSION_FAILED;
	}
	if (id==MPDU) receive_frame(io->packet+4,io->length);
	return id;
}

static bool command(unsigned int id, const void *buf, size_t size)
{
	last_cmd=id;
	if (state==WLAN_FAULT || !iwl_send(io,id>>8,id&255,buf,size)) return false;
	uint64_t start=timer_monotonic_ns();
	while (timer_monotonic_ns()-start<1000000000ULL) {
		int event=poll_event();
		if (event<0) return false;
		if (event && iwl_ack(io,event,le16(io->packet+2))) return true;
		__asm__ volatile("pause");
	}
	fault();
	return false;
}

// reserve airtime before the unassociated station has a normal quota.
// SESSION_PROTECTION_CMD v2: link, action, association, TU, repeats, interval
static bool session_start(void)
{
	uint32_t request[6]={0,ADD,0,900000/1024,0,0};
	session=SESSION_WAIT;
	if (!command(SESSION_CMD,request,sizeof(request))) {
		session=SESSION_IDLE;
		return false;
	}
	uint64_t start=timer_monotonic_ns();
	while (session==SESSION_WAIT && timer_monotonic_ns()-start<500000000ULL) {
		if (poll_event()<0) return false;
		__asm__ volatile("pause");
	}
	if (session==SESSION_ACTIVE) return true;
	mgmt_failure=session==SESSION_WAIT ? WLAN_MGMT_SESSION_TIMEOUT : WLAN_MGMT_SESSION_DENIED;
	return false;
}

static bool session_stop(void)
{
	uint32_t request[6]={0,REMOVE};
	bool cancel=session==SESSION_ACTIVE || session==SESSION_WAIT;
	session=SESSION_IDLE;
	return !cancel || command(SESSION_CMD,request,sizeof(request));
}

// Intel fw/api/mac-cfg.h MAC v3, LINK v7, STA v2 and PHY v4
static bool mac_cmd(unsigned int action)
{
	uint32_t m[13]={0,action,5,0,0,14};
	memcpy(m+3,dev.mac_address,6);
	if (aid && action==MODIFY) { m[9]=1; m[10]=aid; }
	return command(MAC,m,sizeof(m));
}

static bool link_cmd(unsigned int action, unsigned int mask, bool active)
{
	uint32_t l[52]={action,0,0,action==MODIFY ? 0 : 255,0,0,mask,active};
	memcpy(l+4,dev.mac_address,6);
	memcpy(l+42,ap.bssid,6);
	l[9]=ap.channel<=14 ? 15 : 0;
	l[10]=0x15;
	l[11]=!!(ap.capabilities&32);
	l[12]=!!(ap.capabilities&1024);
	for (int i=0;i<4;i++) {
		l[15+i*2]=0x03ff000f;
		l[16+i*2]=3;
	}
	l[34]=ap.interval;
	l[35]=ap.interval*ap.dtim;
	return command(LINK,l,sizeof(l));
}

static bool phy_cmd(unsigned int action)
{
	uint32_t phy[8]={0,action,ap.channel,ap.channel<=14};
	return command(PHY,phy,sizeof(phy));
}

static bool peer_cmd(void)
{
	uint32_t s[26]={0};
	memcpy(s+2,ap.bssid,6);
	memcpy(s+4,ap.bssid,6);
	s[7]=aid;
	return command(STA,s,sizeof(s));
}

static bool queue_cmd(unsigned int index, bool remove)
{
	uint64_t addr=io->boot->base+offsetof(struct iwl_queue_memory,tx)+index*sizeof(struct iwl_tx_ring);
	uint32_t q[9]={remove,1,index==MGMT ? 15 : 0,0,5};
	if (!remove) {
		q[5]=addr+offsetof(struct iwl_tx_ring,bytes);
		q[7]=addr;
	} else q[4]=0;
	if (!command(SCD,q,sizeof(q))) return false;
	if (remove) { queues[index].number=0; return true; }
	unsigned int number=le16(io->packet+4);
	if (io->length!=8 || le16(io->packet+6) || !number || number>=512 || number==queues[1-index].number) {
		fault();
		return false;
	}
	queues[index]=(struct tx_queue){number,le16(io->packet+8)};
	return true;
}

static bool configure(void)
{
	return mac_cmd(ADD) && link_cmd(ADD,0,false) && phy_cmd(ADD) &&
	    link_cmd(MODIFY,2,false) && link_cmd(MODIFY,1,true) && peer_cmd() &&
	    queue_cmd(MGMT,false) && queue_cmd(DATA,false);
}

static bool transmit_mpdu(unsigned int index, size_t len)
{
	struct tx_queue *q=&queues[index];
	if (state==WLAN_FAULT || lost || !q->number || len<24 || len>sizeof(frame)) return false;
	struct iwl_tx_ring *ring=&io->boot->rx->tx[index];
	unsigned int slot=q->next&255;
	uint64_t addr=io->boot->base+offsetof(struct iwl_queue_memory,tx)+
	    index*sizeof(*ring)+offsetof(struct iwl_tx_ring,frame);
	// legacy four byte header + TX command v10. host supplies CCMP
	uint8_t *p=ring->frame;
	memset(p,0,32);
	p[0]=TX;
	p[2]=slot;
	p[3]=q->number&0x1f;
	put16(p+4,len);
	p[6]=index==MGMT ? 7 : 3;
	p[9]=12;
	put16(p+20,((nvm->tx&1 ? 1 : 2)<<14) | (ap.channel>14 ? 256 : 0));
	memcpy(p+32,frame,len);
	struct iwl_cmd_desc *d=&ring->tfd[slot];
	d->tb[0]=(struct iwl_cmd_tb){20,addr};
	d->tb[1]=(struct iwl_cmd_tb){36,addr+20};
	d->tb[2]=(struct iwl_cmd_tb){len-24,addr+56};
	d->count=3;
	ring->bytes[slot]=len;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	q->next++;
	if (index==MGMT)
		trace=(struct wlan_tx_trace){.queue=q->number,.next=q->next};
	last_cmd=TX;
	io->bar[0x460/4]=(unsigned int)q->number<<16 | q->next;
	uint64_t start=timer_monotonic_ns();
	while (timer_monotonic_ns()-start<500000000ULL) {
		int event=poll_event();
		if (event<0) return false;
		if (event!=TX && event!=0x11c) continue;
		if (index==MGMT) {
			trace.events++;
			trace.length=io->length;
			trace.reported_queue=io->length>=38 ? le16(io->packet+40) : 0;
			trace.reported_next=io->length>=48 ? le16(io->packet+48) : 0;
		}
		if (io->length>=48 && io->packet[4]==1 &&
		    le16(io->packet+40)==q->number && le16(io->packet+48)==q->next) {
			tx_status=io->packet[44];
			return tx_status==1 || tx_status==2;
		}
		__asm__ volatile("pause");
	}
	if (index==MGMT) mgmt_failure=WLAN_MGMT_TX_TIMEOUT;
	fault();
	return false;
}

static void header(unsigned int type, unsigned int flags, const uint8_t *dst)
{
	frame[0]=type;
	frame[1]=flags;
	put16(frame+2,0);
	memcpy(frame+4,ap.bssid,6);
	memcpy(frame+10,dev.mac_address,6);
	memcpy(frame+16,dst,6);
	put16(frame+22,sequence++<<4);
}

static bool send_data(const uint8_t *dst, const uint8_t *type,
    const uint8_t *body, size_t length, bool encrypt)
{
	if (length>1500) return false;
	header(8,encrypt ? 0x41 : 1,dst);
	memcpy(payload,snap,6);
	memcpy(payload+6,type,2);
	memcpy(payload+8,body,length);
	if (encrypt) {
		if (!wpa_encrypt(&keys,frame,payload,length+8,frame+24)) return false;
	} else memcpy(frame+24,payload,length+8);
	return transmit_mpdu(DATA,length+32+(encrypt ? 16 : 0));
}

static bool management(bool assoc)
{
	static const uint8_t rates24[]={1,8,130,132,139,150,12,18,24,36,50,4,48,72,96,108};
	static const uint8_t rates5[]={1,8,140,18,152,36,176,72,96,108};
	header(assoc ? 0 : 0xb0,0,ap.bssid);
	size_t len=30;
	if (!assoc) {
		put16(frame+24,0);
		put16(frame+26,1);
		put16(frame+28,0);
	} else {
		put16(frame+24,1 | (ap.capabilities & 0x430));
		put16(frame+26,10);
		frame[28]=0;
		frame[29]=ap.length;
		memcpy(frame+30,ap.ssid,ap.length);
		len+=ap.length;
		bool low=ap.channel<=14;
		size_t n=low ? sizeof(rates24) : sizeof(rates5);
		memcpy(frame+len,low ? rates24 : rates5,n);
		len+=n;
		if (ap.security==WLAN_PSK) {
			memcpy(frame+len,iwl_client_rsn,sizeof(iwl_client_rsn));
			len+=sizeof(iwl_client_rsn);
		}
	}
	tx_status=response_status=0;
	if (!transmit_mpdu(MGMT,len)) {
		if (!mgmt_failure)
			mgmt_failure=state==WLAN_FAULT ? WLAN_MGMT_RADIO_FAULT : WLAN_MGMT_TX_FAILED;
		return false;
	}
	uint64_t start=timer_monotonic_ns();
	while (!lost && !rejected && timer_monotonic_ns()-start<1500000000ULL) {
		if (assoc ? aid!=0 : authenticated) return true;
		if (poll_event()<0) break;
		__asm__ volatile("pause");
	}
	mgmt_failure=state==WLAN_FAULT ? WLAN_MGMT_RADIO_FAULT :
	    rejected ? WLAN_MGMT_REJECTED : lost ? WLAN_MGMT_LOST : WLAN_MGMT_NO_RESPONSE;
	return false;
}

static bool respond_key(const uint8_t *pmk, const uint8_t *nonce)
{
	static const uint8_t type[]={0x88,0x8e};
	bool encrypt=keys.installed;
	size_t n=wpa_key(&keys,&ap,dev.mac_address,pmk,nonce,eapol,eapol_size,reply);
	eapol_size=0;
	return n && send_data(ap.bssid,type,reply,n,encrypt);
}

static void leave(void)
{
	if (state!=WLAN_FAULT && ap.channel) {
		state=WLAN_IDLE;
		if (authenticated && !lost) {
			header(0xc0,0,ap.bssid);
			put16(frame+24,3);
			(void)transmit_mpdu(MGMT,26);
		}
		uint32_t peer=0;
		if (!session_stop() || !queue_cmd(DATA,true) || !queue_cmd(MGMT,true) ||
		    !command(REMOVE_STA,&peer,sizeof(peer)) ||
		    !link_cmd(MODIFY,1,false) || !link_cmd(REMOVE,0,false) ||
		    !phy_cmd(REMOVE) || !mac_cmd(REMOVE)) fault();
	}
	wpa_clear(&keys);
	memset(&ap,0,sizeof(ap));
	aid=queued=eapol_size=0;
	authenticated=rejected=lost=false;
}

static void report(struct wlan_ap *dst, const struct iwl_network *src)
{
	memcpy(dst->bssid,src->bssid,6);
	memcpy(dst->ssid,src->ssid,src->length);
	dst->length=src->length;
	dst->channel=src->channel;
	dst->energy=src->energy;
	dst->security=src->security;
}

static unsigned int join(const struct wlan_request *r, struct wlan_ap *blocked)
{
	last_cmd=IWL_MCC_UPDATE;
	if (!iwl_refresh_mcc()) {
		fault();
		return WLAN_CONFIG_ERROR;
	}
	last_cmd=0;
	const struct iwl_network *best=NULL, *restricted=NULL;
	for (unsigned int i=0;i<scan->count;i++) {
		const struct iwl_network *a=&scan->networks[i];
		if (!a->length || a->length!=r->length || a->security!=r->security ||
		    memcmp(a->ssid,r->ssid,r->length) || (a->capabilities&3)!=1 || !a->interval)
			continue;
		const struct iwl_network **candidate =
		    iwl_channel_policy(nvm, a->channel, NULL) == WLAN_CH_OK ? &best : &restricted;
		if (!*candidate || (a->energy && (!(*candidate)->energy || a->energy<(*candidate)->energy)))
			*candidate=a;
	}
	if (!best) {
		if (!restricted) return WLAN_NOT_FOUND;
		report(blocked,restricted);
		return WLAN_RESTRICTED;
	}
	uint8_t nonce[32];
	if (r->security==WLAN_PSK && kernel_rdseed_bytes(nonce,sizeof(nonce))!=KERNEL_RDSEED_OK)
		return WLAN_NO_ENTROPY;
	ap=*best;
	if (!configure()) { fault(); return WLAN_CONFIG_ERROR; }
	if (!session_start()) return WLAN_CONFIG_ERROR;
	if (!management(false)) return WLAN_AUTH_ERROR;
	if (!management(true)) return WLAN_ASSOC_ERROR;
	if (!mac_cmd(MODIFY) || !link_cmd(MODIFY,0x1e,true) || !peer_cmd() || !session_stop())
		return WLAN_CONFIG_ERROR;
	uint64_t start=timer_monotonic_ns();
	while (ap.security==WLAN_PSK && !keys.installed) {
		if (lost || timer_monotonic_ns()-start>5000000000ULL ||
		    poll_event()<0 || (eapol_size && !respond_key(r->pmk,nonce)))
			return WLAN_KEY_ERROR;
	}
	if (lost) return WLAN_ASSOC_ERROR;
	state=WLAN_JOINED;
	last_seen=timer_monotonic_ns();
	return WLAN_OK;
}

static void control(const struct wlan_request *r, struct wlan_status *out)
{
	if (__atomic_test_and_set(&busy,__ATOMIC_ACQUIRE)) { out->result=WLAN_BUSY; return; }
	if (state==WLAN_FAULT) out->result=WLAN_RADIO_ERROR;
	else if (r->action==WLAN_DISCONNECT) leave();
	else if (r->action && state==WLAN_JOINED) out->result=WLAN_BUSY;
	else if (r->action==WLAN_SCAN) {
		if (!iwl_rescan(&last_cmd)) {
			out->result=WLAN_SCAN_ERROR;
			if (io->outstanding) fault();
		}
	} else if (r->action==WLAN_CONNECT) {
		trace=(struct wlan_tx_trace){0};
		tx_status=response_status=0;
		mgmt_failure=WLAN_MGMT_OK;
		out->result=join(r,&out->current);
		if (mgmt_failure) {
			report(&out->current,&ap);
			out->trace=trace;
			out->mgmt_failure=mgmt_failure;
			out->mgmt_status=mgmt_failure==WLAN_MGMT_REJECTED ? response_status : tx_status;
		}
		if (out->result) {
			out->last_command=last_cmd;
			leave();
		}
	}
	if (!out->last_command) out->last_command=last_cmd;
	out->state=state;
	out->tx=tx_count;
	out->rx=rx_count;
	memcpy(out->mac,dev.mac_address,6);
	out->count=scan->count;
	for (unsigned int i=0;i<scan->count;i++) report(&out->aps[i],&scan->networks[i]);
	if (!out->mgmt_failure) {
		struct wlan_channels *channels=&out->channels;
		*channels=(struct wlan_channels){0};
		memcpy(channels->country,nvm->country,2);
		for (unsigned int i=0;i<scan->count;i++) {
			if (iwl_channel_policy(nvm,scan->networks[i].channel,NULL)!=WLAN_CH_OK)
				channels->restricted[i/8] |= 1U << (i%8);
		}
		if (out->result==WLAN_RESTRICTED)
			channels->reason=iwl_channel_policy(nvm,out->current.channel,&channels->flags);
		else
			report(&out->current,&ap);
	}
	__atomic_clear(&busy,__ATOMIC_RELEASE);
}

static int init(struct net_device *d)
{
	return d==&dev ? NET_DEVICE_OK : NET_DEVICE_INVALID;
}

static void stop(struct net_device *d)
{
	(void)d;
	leave();
}

static bool link_up(const struct net_device *d)
{
	return d==&dev && state==WLAN_JOINED && !lost;
}

static int transmit(struct net_device *d, struct netbuf_ref packet)
{
	if (__atomic_test_and_set(&busy,__ATOMIC_ACQUIRE)) return NET_DEVICE_UNAVAILABLE;
	uint8_t *data=netbuf_data(packet,NETBUF_OWNER_CORE);
	size_t len=netbuf_length(packet,NETBUF_OWNER_CORE);
	bool ok=link_up(d) && data && len>=14 && !memcmp(data+6,d->mac_address,6) &&
	    send_data(data,data+12,data+14,len-14,keys.installed) &&
	    netbuf_transfer(packet,NETBUF_OWNER_CORE,NETBUF_OWNER_DEVICE);
	if (ok) tx_count++;
	__atomic_clear(&busy,__ATOMIC_RELEASE);
	return ok ? NET_DEVICE_OK : NET_DEVICE_IO_ERROR;
}

static int wait_tx(struct net_device *d, struct netbuf_ref packet, size_t limit)
{
	return d==&dev && limit && netbuf_transfer(packet,NETBUF_OWNER_DEVICE,NETBUF_OWNER_CORE)
	    ? NET_DEVICE_OK : NET_DEVICE_IO_ERROR;
}

static int receive(struct net_device *d, size_t budget, struct netbuf_ref *packets,
    size_t capacity, size_t *count)
{
	(void)d;
	*count=0;
	if (__atomic_test_and_set(&busy,__ATOMIC_ACQUIRE)) return NET_DEVICE_OK;
	for (size_t i=0;i<budget && poll_event()>0;i++) {}
	if ((state==WLAN_FAULT && ap.channel) || (state==WLAN_JOINED &&
	    (lost || timer_monotonic_ns()-last_seen>30000000000ULL ||
	    (eapol_size && !respond_key(NULL,NULL))))) leave();
	while (queued && *count<budget && *count<capacity) {
		struct netbuf_ref ref;
		if (!netbuf_alloc(NETBUF_OWNER_DEVICE,&ref)) break;
		size_t len=fifo[read_pos].length;
		memcpy(netbuf_data(ref,NETBUF_OWNER_DEVICE),fifo[read_pos].bytes,len);
		if (!netbuf_set_length(ref,NETBUF_OWNER_DEVICE,len) ||
		    !netbuf_transfer(ref,NETBUF_OWNER_DEVICE,NETBUF_OWNER_CORE)) {
			netbuf_release(ref,NETBUF_OWNER_DEVICE);
			break;
		}
		packets[(*count)++]=ref;
		read_pos=(read_pos+1)%16;
		queued--;
	}
	__atomic_clear(&busy,__ATOMIC_RELEASE);
	return NET_DEVICE_OK;
}

bool iwl_station_start(struct iwl_transport *t, struct iwl_scan *results,
    const struct iwl_nvm *profile)
{
	static const struct net_device_ops ops={init,stop,link_up,transmit,wait_tx,receive};
	io=t;
	scan=results;
	nvm=profile;
	dev.name="wlan0";
	dev.operations=&ops;
	dev.mtu=1500;
	// BZ prefers the OEM strap address and falls back to OTP
	for (int offset=0x38;offset>=0x30;offset-=8) {
		uint32_t a=t->bar[offset/4], b=t->bar[offset/4+1];
		if ((a&0x01000000) || !(a|(b&65535)) || b==UINT32_MAX) continue;
		for (int i=0;i<4;i++) dev.mac_address[i]=a>>(24-8*i);
		dev.mac_address[4]=b>>8;
		dev.mac_address[5]=b;
		if (!netbuf_pool_init() || net_device_start(&dev)!=NET_DEVICE_OK) break;
		if (kernel_driver_wlan_attach(&dev,control)) return true;
		net_device_stop(&dev);
		break;
	}
	klog("iwlprobe: wlan0 attach failed (MAC or network stack)\n");
	return false;
}
