#include "wpa.h"
#include <assert.h>
#include <string.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

/* Use OpenSSL as an independent authenticator in host tests only. */
static void mic(uint8_t *p, size_t n, const uint8_t *ptk, bool verify)
{
	uint8_t saved[16], digest[20];
	memcpy(saved,p+81,16);
	memset(p+81,0,16);
	assert(HMAC(EVP_sha1(),ptk,16,p,n,digest,NULL));
	if (verify) assert(!memcmp(saved,digest,16));
	memcpy(p+81,digest,16);
}

int main(void)
{
	struct wpa_keys k={0};
	struct iwl_network ap={.bssid={2,0,0,0,0,2},.rsn_len=20};
	memcpy(ap.rsn,iwl_client_rsn+2,20);
	uint8_t mac[]={2,0,0,0,0,1},nonce[32],reply[WPA_MAX_KEY],pmk[32],ptk[60];
	assert(PKCS5_PBKDF2_HMAC_SHA1("password",8,(const uint8_t *)"IEEE",4,4096,32,pmk));
	uint8_t seed[100]="Pairwise key expansion";
	memcpy(seed+23,mac,6);
	memcpy(seed+29,ap.bssid,6);
	memset(seed+35,'A',32);
	memset(seed+67,'S',32);
	for (int i=0;i<3;i++) {
		seed[99]=i;
		assert(HMAC(EVP_sha1(),pmk,32,seed,sizeof(seed),ptk+20*i,NULL));
	}
	uint8_t m1[99]={2,3,0,95,2,0,0x8a,0,16,[16]=1};
	memset(m1+17,'A',32);
	memset(nonce,'S',32);
	assert(wpa_key(&k,&ap,mac,pmk,nonce,m1,sizeof(m1),reply)==121);
	assert(k.pending && !k.installed && !memcmp(k.ptk,ptk,48));
	assert(reply[5]==1 && reply[6]==10 && !memcmp(reply+99,iwl_client_rsn,22));
	mic(reply,121,ptk,true);
	uint8_t m3[155]={2,3,0,151,2,0x13,0xca,0,16,[16]=2,[98]=56};
	memset(m3+17,'A',32);
	uint8_t kde[48]={[22]=221,22,0,15,172,1,1,0,[46]=221};
	memcpy(kde,iwl_client_rsn,22);
	memset(kde+30,'G',16);
	EVP_CIPHER_CTX *ctx=EVP_CIPHER_CTX_new();
	int n;
	assert(ctx && EVP_EncryptInit_ex(ctx,EVP_aes_128_wrap(),NULL,ptk+16,NULL));
	assert(EVP_EncryptUpdate(ctx,m3+99,&n,kde,sizeof(kde)) && n==56);
	EVP_CIPHER_CTX_free(ctx);
	mic(m3,sizeof(m3),ptk,false);
	m3[81]^=1;
	assert(!wpa_key(&k,&ap,mac,pmk,nonce,m3,sizeof(m3),reply));
	assert(!k.installed && !k.have_gtk);
	m3[81]^=1;
	assert(wpa_key(&k,&ap,mac,pmk,nonce,m3,sizeof(m3),reply)==99);
	assert(reply[5]==3 && reply[6]==10 && k.installed && k.gtk_id==1);
	mic(reply,99,ptk,true);
	for (int i=0;i<16;i++) assert(k.gtk[i]=='G');
	uint8_t hdr[24]={8,0x42,[10]=2}, body[32], clear[16];
	assert(wpa_encrypt(&k,hdr,ptk,16,body));
	body[31]^=1;
	assert(!wpa_decrypt(&k,hdr,body,32,clear));
	body[31]^=1;
	assert(wpa_decrypt(&k,hdr,body,32,clear) && !memcmp(clear,ptk,16));
	assert(!wpa_key(&k,&ap,mac,pmk,nonce,m3,sizeof(m3),reply));
	assert(k.tx_pn==1 && !wpa_decrypt(&k,hdr,body,32,clear));
	wpa_clear(&k);
	assert(!memcmp(&k,&(struct wpa_keys){0},sizeof(k)));
}
