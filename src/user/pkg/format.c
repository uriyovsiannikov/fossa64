#include "format.h"
#include "sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t pkg_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}
void pkg_put_u32(uint8_t *p, uint32_t n)
{
	for (unsigned i = 0; i < 4; i++)
		p[i] = (uint8_t)(n >> (i * 8));
}
int pkg_identifier(const char *s, size_t capacity)
{
	size_t n = strnlen(s, capacity);
	if (!n || n == capacity || s[0] == '.' || s[0] == '-')
		return 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
		      c == '+'))
			return 0;
	}
	return 1;
}
static int printable(const char *s, size_t cap)
{
	size_t n = strnlen(s, cap);
	if (n == cap)
		return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)s[i] < 32 || (unsigned char)s[i] > 126)
			return 0;
	return 1;
}
int pkg_path(const char *path)
{
	size_t n = strnlen(path, PKG_PATH_SIZE);
	if (!n || n == PKG_PATH_SIZE || path[0] == '/' || path[n - 1] == '/')
		return 0;
	// packages can add applications/data, never the kernel, configuration or DB
	if (strncmp(path, "usr/", 4) && strncmp(path, "opt/", 4))
		return 0;
	const char *component = path;
	for (size_t i = 0; i <= n; i++) {
		unsigned char c = (unsigned char)path[i];
		if (c == 0 || c == '/') {
			size_t length = (size_t)(path + i - component);
			if (!length || (length == 1 && component[0] == '.') ||
			    (length == 2 && component[0] == '.' && component[1] == '.'))
				return 0;
			component = path + i + 1;
		} else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			     (c >= '0' && c <= '9') || c == '.' || c == '_' ||
			     c == '-' || c == '+'))
			return 0;
	}
	return 1;
}
// Sort '/' before any nonempty component character. This keeps a file
// adjacent to its first descendant even when names like "x-1" also exist.
int pkg_path_compare(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	int left = *a == '/' ? 1 : (unsigned char)*a;
	int right = *b == '/' ? 1 : (unsigned char)*b;
	return left - right;
}

int pkg_path_conflict(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (!*a && (!*b || *b == '/')) || (!*b && *a == '/');
}

static int compare_files(const void *a, const void *b)
{
	return pkg_path_compare(((const struct pkg_file *)a)->path,
				((const struct pkg_file *)b)->path);
}

void pkg_archive_release(struct pkg_archive *archive)
{
	free(archive->files);
	*archive = (struct pkg_archive){0};
}

static const char *parse_files(const uint8_t *bytes, size_t size, int record,
	struct pkg_archive *out)
{
	size_t offset = PKG_HEADER_SIZE;
	size_t total = PKG_HEADER_SIZE + out->count * PKG_ENTRY_SIZE;
	for (uint32_t i = 0; i < out->count; i++) {
		if (size - offset < PKG_ENTRY_SIZE)
			return "truncated file header";
		struct pkg_file *f = &out->files[i];
		f->header = bytes + offset;
		f->path = (const char *)f->header;
		f->mode = pkg_u32(f->header + 192);
		f->size = pkg_u32(f->header + 196);
		f->hash = f->header + 200;
		if (!pkg_path(f->path))
			return "unsafe package path";
		if (f->mode != 0644 && f->mode != 0755)
			return "unsupported file mode";
		if (f->size > PKG_MAX_SIZE - total)
			return "file data exceeds archive length range";
		total += f->size;
		offset += PKG_ENTRY_SIZE;
		f->data = record ? NULL : bytes + offset;
		if (!record) {
			uint8_t hash[32];
			if (f->size > size - offset)
				return "truncated file data";
			pkg_sha256(f->data, f->size, hash);
			if (memcmp(hash, f->hash, 32))
				return "file SHA-256 mismatch";
			offset += f->size;
		}
	}
	if (offset != size)
		return "unexpected trailing data";
	qsort(out->files, out->count, sizeof(*out->files), compare_files);
	for (uint32_t i = 1; i < out->count; i++)
		if (pkg_path_conflict(out->files[i - 1].path, out->files[i].path))
			return "duplicate or conflicting package paths";
	return NULL;
}

const char *pkg_parse(const uint8_t *bytes, size_t size, int record,
		      struct pkg_archive *out)
{
	*out = (struct pkg_archive){0};
	if (size < PKG_HEADER_SIZE || size > PKG_MAX_SIZE)
		return "invalid package length";
	if (memcmp(bytes, record ? PKG_RECORD_MAGIC : PKG_ARCHIVE_MAGIC, 8))
		return "unsupported package format";
	if (!record && pkg_u32(bytes + 8) != size)
		return "package length mismatch";
	if (record && pkg_u32(bytes + 8) > PKG_DELETING)
		return "invalid installation state";
	out->name = (const char *)bytes + 16;
	out->version = (const char *)bytes + 80;
	out->description = (const char *)bytes + 112;
	out->count = pkg_u32(bytes + 12);
	out->installed = record ? pkg_u32(bytes + 8) : 0;
	if (!pkg_identifier(out->name, PKG_NAME_SIZE) ||
	    !pkg_identifier(out->version, PKG_VERSION_SIZE) ||
	    !printable(out->description, PKG_DESCRIPTION_SIZE))
		return "invalid package metadata";
	if (!out->count ||
	    out->count > (size - PKG_HEADER_SIZE) / PKG_ENTRY_SIZE)
		return "invalid package file count";
	out->files = calloc(out->count, sizeof(*out->files));
	if (out->files == NULL) {
		pkg_archive_release(out);
		return "cannot allocate package file table";
	}
	const char *error = parse_files(bytes, size, record, out);
	if (error != NULL)
		pkg_archive_release(out);
	return error;
}

static int copy_field(char *target, size_t capacity, const char *text)
{
	size_t n = strlen(text);
	if (n >= capacity)
		return 0;
	memcpy(target, text, n + 1);
	return 1;
}
static const char *parse_rows(char *text, struct pkg_index_entry **table, size_t *count)
{
	const char magic[] = "OSPKG-INDEX-1\n";
	*count = 0;
	if (strncmp(text, magic, sizeof(magic) - 1))
		return "unsupported repository index";
	char *line = text + sizeof(magic) - 1;
	size_t capacity = 0;
	while (*line) {
		char *end = strchr(line, '\n');
		if (!end)
			return "truncated repository index";
		*end = 0;
		char *fields[6];
		fields[0] = line;
		for (unsigned i = 1; i < 6; i++) {
			char *tab = strchr(fields[i - 1], '\t');
			if (!tab)
				return "invalid index row";
			*tab = 0;
			fields[i] = tab + 1;
		}
		if (strchr(fields[5], '\t'))
			return "invalid index description";
		if (*count == capacity) {
			if (capacity > SIZE_MAX / 2 / sizeof(**table))
				return "repository index size overflow";
			size_t next = capacity ? capacity * 2 : 16;
			void *grown = realloc(*table, next * sizeof(**table));
			if (!grown)
				return "cannot allocate repository index";
			*table = grown;
			capacity = next;
		}
		struct pkg_index_entry *e = &(*table)[*count];
		if (!copy_field(e->name, sizeof(e->name), fields[0]) ||
		    !copy_field(e->version, sizeof(e->version), fields[1]) ||
		    !copy_field(e->hash, sizeof(e->hash), fields[3]) ||
		    !copy_field(e->filename, sizeof(e->filename), fields[4]) ||
		    !copy_field(e->description, sizeof(e->description), fields[5]))
			return "index field too long";
		if (!pkg_identifier(e->name, sizeof(e->name)) ||
		    !pkg_identifier(e->version, sizeof(e->version)) ||
		    !printable(e->description, sizeof(e->description)))
			return "invalid index metadata";
		uint32_t size = 0;
		const char *s = fields[2];
		if (!*s)
			return "missing package size";
		while (*s) {
			if (*s < '0' || *s > '9' ||
			    size > (PKG_MAX_SIZE - (unsigned)(*s - '0')) / 10)
				return "invalid package size";
			size = size * 10 + (unsigned)(*s++ - '0');
		}
		if (size < PKG_HEADER_SIZE)
			return "invalid package size";
		e->size = size;
		if (strlen(e->hash) != 64)
			return "invalid package digest";
		for (unsigned i = 0; i < 64; i++)
			if (!((e->hash[i] >= '0' && e->hash[i] <= '9') ||
			      (e->hash[i] >= 'a' && e->hash[i] <= 'f')))
				return "invalid package digest";
		char expected[sizeof(e->filename)];
		snprintf(expected, sizeof(expected), "%s-%s.spkg", e->name, e->version);
		if (strcmp(expected, e->filename))
			return "invalid package filename";
		(*count)++;
		line = end + 1;
	}
	return NULL;
}

static int compare_names(const void *a, const void *b)
{
	return strcmp(((const struct pkg_index_entry *)a)->name,
		      ((const struct pkg_index_entry *)b)->name);
}

const char *pkg_index_parse(char *text, struct pkg_index_entry **entries, size_t *count)
{
	*entries = NULL;
	const char *error = parse_rows(text, entries, count);
	if (!error && *count > 1) {
		qsort(*entries, *count, sizeof(**entries), compare_names);
		for (size_t i = 1; i < *count; i++)
			if (!strcmp((*entries)[i - 1].name, (*entries)[i].name)) {
				error = "multiple versions of one package in repository";
				break;
			}
	}
	if (error) {
		free(*entries);
		*entries = NULL;
		*count = 0;
	}
	return error;
}
