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

static void build_m3(uint8_t m3[155], const uint8_t ptk[60])
{
	memset(m3,0,155);
	memcpy(m3,(uint8_t[]){2,3,0,151,2,0x13,0xca,0,16},9);
	m3[16]=2;
	m3[98]=56;
	memset(m3+17,'A',32);
	uint8_t kde[48]={[22]=221,22,0,15,172,1,1,0,[46]=221};
	memcpy(kde,iwl_client_rsn,22);
	memset(kde+30,'G',16);
	EVP_CIPHER_CTX *ctx=EVP_CIPHER_CTX_new();
	int n;
	assert(ctx && EVP_EncryptInit_ex(ctx,EVP_aes_128_wrap(),NULL,ptk+16,NULL));
	assert(EVP_EncryptUpdate(ctx,m3+99,&n,kde,sizeof(kde)) && n==56);
	EVP_CIPHER_CTX_free(ctx);
	mic(m3,155,ptk,false);
}
