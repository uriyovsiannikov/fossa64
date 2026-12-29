#ifndef FOSSA64_PKG_FORMAT_H
#define FOSSA64_PKG_FORMAT_H
#include <stddef.h>
#include <stdint.h>
// OSPKG001 stores its total byte length as a little-endian uint32_t.
// File headers count towards that length, including for empty files.
#define PKG_MAX_SIZE UINT32_MAX
#define PKG_MAX_FILES ((PKG_MAX_SIZE - PKG_HEADER_SIZE) / PKG_ENTRY_SIZE)
#define PKG_HEADER_SIZE 304U
#define PKG_ENTRY_SIZE 232U
#define PKG_NAME_SIZE 64U
#define PKG_VERSION_SIZE 32U
#define PKG_DESCRIPTION_SIZE 192U
#define PKG_PATH_SIZE 192U
#define PKG_INDEX_MAX UINT32_MAX
#define PKG_ARCHIVE_MAGIC "OSPKG001"
#define PKG_RECORD_MAGIC "OSDB0001"
enum pkg_state { PKG_INCOMPLETE, PKG_INSTALLED, PKG_DELETING };
struct pkg_file {
	const char *path;
	uint32_t mode, size;
	const uint8_t *hash, *data, *header;
};
struct pkg_archive {
	const char *name, *version, *description;
	uint32_t count, installed;
	struct pkg_file *files;
};
struct pkg_index_entry {
	char name[PKG_NAME_SIZE], version[PKG_VERSION_SIZE], hash[65];
	char filename[PKG_NAME_SIZE + PKG_VERSION_SIZE + 8],
	    description[PKG_DESCRIPTION_SIZE];
	uint32_t size;
};
uint32_t pkg_u32(const uint8_t *);
void pkg_put_u32(uint8_t *, uint32_t);
int pkg_identifier(const char *, size_t);
int pkg_path(const char *);
// Parsed file tables are in component order, with parents before descendants.
int pkg_path_compare(const char *, const char *);
int pkg_path_conflict(const char *, const char *);
// parsers return NULL on success, a constant diagnostic on failure.
// a successful pkg_parse owns a file table; release it before parsing again.
// input bytes must outlive the parsed archive. failure leaves no allocation
const char *pkg_parse(const uint8_t *, size_t, int record, struct pkg_archive *);
void pkg_archive_release(struct pkg_archive *);
// Parse in place. The caller owns the returned entries and frees them with free().
const char *pkg_index_parse(char *, struct pkg_index_entry **, size_t *);
#endif
