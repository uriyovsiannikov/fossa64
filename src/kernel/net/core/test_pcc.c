#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "kernel/netdev.h"
#include "kernel/pcc.h"
#include "kernel/pcc_native.h"

static struct netbuf_ref batch[4];

static unsigned int
allow_all(const uint8_t *frame, size_t length)
{
	(void)frame;
	(void)length;
	return 1;
}

static unsigned int
allow_ipv4(const uint8_t *frame, size_t length)
{
	assert(length >= 14 && frame[12] == 8);
	return frame[13] == 0;
}

static void
test_restrictions(void)
{
	struct pcc_program program = {.count = 1, .code = {{.rank = 1}}};
	uint8_t frame[14] = {0};
	assert(!pcc_publish_native(&program, allow_all, false));
	assert(!pcc_publish_native(&program, NULL, true));
	assert(pcc_publish_native(&program, allow_all, true));
	assert(!pcc_accept(frame, sizeof(frame)));
	frame[12] = 8;
	frame[13] = 6;
	assert(pcc_accept(frame, sizeof(frame)));
	assert(pcc_publish_native(&program, allow_ipv4, true));
	assert(!pcc_accept(frame, sizeof(frame)));
	assert(!pcc_accept(frame, 13));
	for (unsigned i = 2; i < PCC_EXTRA_LIMIT; i++)
		assert(pcc_publish_native(&program, allow_all, true));
	assert(!pcc_publish_native(&program, allow_all, true));
	assert(!pcc_accept(frame, sizeof(frame)));
	frame[13] = 0;
	assert(pcc_accept(frame, sizeof(frame)));
	struct pcc_stats s = pcc_snapshot();
	assert(s.additional == PCC_EXTRA_LIMIT && s.max_steps == 5 + PCC_EXTRA_LIMIT);
}

static int
receive(struct net_device *dev, size_t budget, struct netbuf_ref *out,
    size_t capacity, size_t *count)
{
	(void)dev;
	assert(capacity >= 4 && budget >= 4);
	for (unsigned i = 0; i < 4; i++) {
		assert(netbuf_alloc(NETBUF_OWNER_CORE, &batch[i]));
		uint8_t *p = netbuf_data(batch[i], NETBUF_OWNER_CORE);
		p[12] = i == 2 ? 0x86 : 8;
		p[13] = i == 3 ? 6 : 0;
		assert(netbuf_set_length(batch[i], NETBUF_OWNER_CORE, i ? 14 : 13));
		out[i] = batch[i];
	}
	*count = 4;
	return NET_DEVICE_OK;
}

static void
test_batch(void)
{
	const struct net_device_ops ops = { .receive = receive };
	struct net_device dev = { .operations = &ops, .state = NET_DEVICE_UP };
	struct netbuf_ref out[4];
	size_t n;

	assert(netbuf_pool_init());
	for (unsigned round = 0; round < NETBUF_POOL_CAPACITY; round++) {
		assert(net_device_receive(&dev, 4, out, 4, &n) == NET_DEVICE_OK);
		assert(n == 2);
		for (unsigned i = 0; i < 2; i++) {
			assert(!netbuf_data(batch[2*i], NETBUF_OWNER_CORE));
			assert(out[i].slot == batch[2*i+1].slot);
			assert(netbuf_release(out[i], NETBUF_OWNER_CORE));
		}
	}
}

int
main(int argc, char **argv)
{
	uint8_t image[4 + 7 * 8], frame[14] = {0};
	assert(argc == 2);
	FILE *f = fopen(argv[1], "rb");
	assert(f && fread(image, 1, sizeof(image), f) == sizeof(image));
	assert(fgetc(f) == EOF);
	fclose(f);
	assert(pcc_accept(frame, 0));
	assert(!pcc_active() && !pcc_snapshot().accepted);
	assert(!pcc_install(NULL, sizeof(image), false));
	assert(!pcc_install(image, 4 + 129 * 8, false));
	for (size_t size = 0; size < sizeof(image); size++)
		assert(!pcc_install(image, size, false));

	/* Corrupt one field at a time in the real assembler's output. */
	static const struct { unsigned offset; uint8_t value; } bad[] = {
		{3, 2}, {4, 99}, {8, 7}, {8, 0}, {9, 0}, {9, 4}, {10, 1},
		{6, 13}, /* fallthrough can no longer promise 14 bytes */
		{14, 14}, /* read exactly at the guaranteed end */
		{18, 15}, /* forged precondition */
		{4 + 2*8 + 6, 1}, /* short branch cannot guarantee even one byte */
		{4 + 6*8, 2}, /* conditional falls off the end */
	};
	for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
		uint8_t *field = &image[bad[i].offset], saved = *field;
		*field = bad[i].value;
		assert(!pcc_install(image, sizeof(image), false));
		*field = saved;
	}
	assert(!pcc_install(image, sizeof(image), true));
	assert(!pcc_active());
	assert(pcc_install(image, sizeof(image), false));
	assert(!pcc_install(image, sizeof(image), false));
	memset(image, 0, sizeof(image));
	frame[12] = 8;
	for (size_t len = 0; len < sizeof(frame); len++)
		assert(!pcc_accept(frame, len));
	for (unsigned type = 0; type <= 0xffff; type++) {
		frame[12] = type >> 8;
		frame[13] = type;
		assert(pcc_accept(frame, 14) == (type == 0x0800 || type == 0x0806));
	}
	test_batch();
	struct pcc_stats stats = pcc_snapshot();
	assert(stats.instructions == 7 && stats.max_steps == 5);
	assert(stats.accepted == 2 + 2 * NETBUF_POOL_CAPACITY);
	assert(stats.dropped == 65534 + sizeof(frame) + 2 * NETBUF_POOL_CAPACITY);
	test_restrictions();
	puts("PCC: proof rejection, all EtherTypes, RX ownership and restrictions passed");
	return 0;
}
