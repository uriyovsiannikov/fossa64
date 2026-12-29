#include "abi/pcc.h"
#include "kernel/pcc_syscall.h"

static uint32_t
read32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool
pcc_syscall_notes(struct pcc_syscalls *policy, const uint8_t *data,
    size_t size, uint64_t align)
{
	if (!policy || (!data && size))
		return false;
	if (!size)
		return true;
	if (align == 0 || align == 1 || align == 2)
		align = 4;
	if (align != 4 && align != 8)
		return false;
	struct pcc_syscalls next = *policy;
	while (size) {
		if (size < 12)
			return false;
		/* Widen both 32-bit sizes before adding headers and rounding. */
		uint64_t namesz = read32(data), descsz = read32(data + 4);
		uint64_t desc = (12 + namesz + align - 1) & ~(align - 1);
		uint64_t end = (desc + descsz + align - 1) & ~(align - 1);
		if (end > size)
			return false;
		if (read32(data + 8) == OS_PCC_NOTE_TYPE) {
			const char *owner;
			if (next.active)
				return false;
			if (namesz == sizeof(OS_PCC_NOTE_NAME))
				owner = OS_PCC_NOTE_NAME;
			else if (namesz == sizeof(OS_PCC_LEGACY_NOTE_NAME))
				owner = OS_PCC_LEGACY_NOTE_NAME;
			else
				return false;
			for (size_t i = 0; i < namesz; i++)
				if (data[12 + i] != owner[i])
					return false;
			if (!pcc_syscall_restrict(&next, data + desc, descsz))
				return false;
		}
		data += end;
		size -= end;
	}
	*policy = next;
	return true;
}
