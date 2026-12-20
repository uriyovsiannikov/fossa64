#include "station.h"
#include "wpa.h"
#include "kernel/driver_api.h"
#include "kernel/rdseed.h"
#include "kernel/timer.h"
#include <string.h>

/* BZ-HR API 100, a single non-MLO infrastructure link. All commands,
 * RX and TX completions share the same polled completion ring. */
enum { PHY=0x108, MAC=0x308, LINK=0x309, STA=0x30a, REMOVE_STA=0x30c,
       SCD=0x517, TX=0x1c, MPDU=0xc1 };
enum { ADD=1, MODIFY, REMOVE };
enum { MGMT, DATA };
static struct iwl_transport *io;
static struct iwl_scan *scan;
static const struct iwl_nvm *nvm;
static struct net_device dev;
static struct iwl_network ap;
static struct wpa_keys keys;
static uint8_t busy;
static unsigned int state, last_cmd, sequence, aid;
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
			rejected=le16(h+28)!=0;
			authenticated=!rejected;
		} else if (h[0]==0x10 && authenticated) {
			rejected=le16(h+26)!=0;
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

/* Never reuse an unacknowledged DMA slot after a timeout. */
static int poll_event(void)
{
	if (state==WLAN_FAULT) return -1;
	enum iwl_rx_result r=iwl_receive(io);
	if (r==IWL_RX_PENDING) return 0;
	if (r!=IWL_RX_OK || le16(io->packet)==2) {
		state=WLAN_FAULT;
		return -1;
	}
	int id=le16(io->packet);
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
	state=WLAN_FAULT;
	return false;
}

/* Intel fw/api/mac-cfg.h MAC v3, LINK v7, STA v2 and PHY v4. */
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
	if (io->length!=8 || !number || number>=512 || number==queues[1-index].number) {
		state=WLAN_FAULT;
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
	if (state==WLAN_FAULT || !q->number || len<24 || len>sizeof(frame)) return false;
	struct iwl_tx_ring *ring=&io->boot->rx->tx[index];
	unsigned int slot=q->next&255;
	uint64_t addr=io->boot->base+offsetof(struct iwl_queue_memory,tx)+
	    index*sizeof(*ring)+offsetof(struct iwl_tx_ring,frame);
	/* Legacy four-byte header + TX command v10. Host supplies CCMP. */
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
	last_cmd=TX;
	io->bar[0x460/4]=(unsigned int)q->number<<16 | q->next;
	uint64_t start=timer_monotonic_ns();
	while (timer_monotonic_ns()-start<500000000ULL) {
		int event=poll_event();
		if (event<0) return false;
		if ((event==TX || event==0x11c) && io->length>=48 && io->packet[4]==1 &&
		    le16(io->packet+40)==q->number && le16(io->packet+48)==q->next)
			return io->packet[44]==1 || io->packet[44]==2;
		__asm__ volatile("pause");
	}
	state=WLAN_FAULT;
	return false;
}
