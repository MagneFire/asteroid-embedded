/* Just enough of a flattened device tree reader to look at the tree the
 * bootloader hands over: walk the structure block for one property. */
#include <string.h>
#include "fdt.h"

#define FDT_MAGIC      0xd00dfeed
#define FDT_BEGIN_NODE 1
#define FDT_END_NODE   2
#define FDT_PROP       3
#define FDT_NOP        4
#define FDT_END        9
#define FDT_MAX_SIZE   0x100000

static uint32_t be32(const void *p)
{
	const uint8_t *b = p;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

bool fdt_valid(const void *fdt)
{
	if (!fdt || ((uintptr_t)fdt & 3))
		return false;
	uint32_t size = be32((const uint8_t *)fdt + 4);
	return be32(fdt) == FDT_MAGIC && size >= 40 && size <= FDT_MAX_SIZE;
}

/* Whether the node name (possibly with a @unit) is the path component
 * comp of length n; a component without @ matches any unit. */
static bool name_is(const char *name, const char *comp, size_t n)
{
	if (strncmp(name, comp, n))
		return false;
	return !name[n] || (name[n] == '@' && !memchr(comp, '@', n));
}

const void *fdt_prop(const void *fdt, const char *path, const char *name, uint32_t *len)
{
	if (!fdt_valid(fdt) || path[0] != '/')
		return NULL;
	const uint8_t *base = fdt;
	uint32_t size = be32(base + 4);
	uint32_t off_struct = be32(base + 8), off_strings = be32(base + 12);
	if (off_struct > size || off_strings > size)
		return NULL;
	const uint8_t *p = base + off_struct, *end = base + size;
	const char *strings = (const char *)base + off_strings;
	uint32_t strings_size = size - off_strings;
	const char *comp[8];
	size_t comp_len[8];
	int ncomp = 0;
	for (const char *c = path + 1; *c && ncomp < 8;) {
		const char *slash = strchr(c, '/');
		size_t n = slash ? (size_t)(slash - c) : strlen(c);
		comp[ncomp] = c;
		comp_len[ncomp++] = n;
		c += n + (slash ? 1 : 0);
	}
	int depth = -1, matched = -1;
	while (p + 4 <= end) {
		uint32_t tok = be32(p);
		p += 4;
		if (tok == FDT_BEGIN_NODE) {
			const char *node = (const char *)p;
			size_t rem = (size_t)(end - p);
			size_t n = strnlen(node, rem);
			if (n == rem)
				return NULL;
			size_t step = (n + 1 + 3) & ~3u;
			if (step > rem)
				return NULL;
			p += step;
			depth++;
			if (depth == 0)
				matched = 0;
			else if (matched == depth - 1 && depth <= ncomp &&
				 name_is(node, comp[depth - 1], comp_len[depth - 1]))
				matched = depth;
		} else if (tok == FDT_END_NODE) {
			if (depth < 0)
				return NULL;
			if (matched == depth)
				matched--;
			depth--;
		} else if (tok == FDT_PROP) {
			if (p + 8 > end)
				return NULL;
			uint32_t plen = be32(p), nameoff = be32(p + 4);
			const uint8_t *val = p + 8;
			size_t rem = (size_t)(end - val);
			if (plen > rem)
				return NULL;
			size_t step = (plen + 3u) & ~3u;
			if (step > rem)
				return NULL;
			p = val + step;
			if (matched == depth && depth == ncomp && nameoff < strings_size) {
				size_t srem = strings_size - nameoff;
				if (strnlen(strings + nameoff, srem) < srem &&
				    !strcmp(strings + nameoff, name)) {
					if (len)
						*len = plen;
					return val;
				}
			}
		} else if (tok != FDT_NOP) {
			break;
		}
	}
	return NULL;
}

bool fdt_strlist_has(const char *list, uint32_t len, const char *s)
{
	size_t slen = strlen(s);
	for (uint32_t i = 0; i < len;) {
		size_t n = strnlen(list + i, len - i);
		if (n == slen && i + n < len && !memcmp(list + i, s, n))
			return true;
		i += n + 1;
	}
	return false;
}

static bool holds(const char *out, unsigned n, const char *v, size_t vlen)
{
	for (unsigned p = 0; p < n;) {
		unsigned q = p;
		while (q < n && out[q] != '/')
			q++;
		if (q - p == vlen && !memcmp(out + p, v, vlen))
			return true;
		p = q + 1;
	}
	return false;
}

unsigned fdt_bootarg(const char *args, uint32_t len, const char *key, char *out, unsigned cap)
{
	size_t klen = strlen(key);
	unsigned n = 0;
	if (!cap)
		return 0;
	for (uint32_t i = 0; i + klen < len && args[i]; i++) {
		if ((i && args[i - 1] != ' ') || memcmp(args + i, key, klen))
			continue;
		uint32_t s = i + (uint32_t)klen, e = s;
		while (e < len && args[e] && args[e] != ' ')
			e++;
		size_t vlen = e - s;
		if (vlen && !holds(out, n, args + s, vlen)) {
			if (n && n + 1 < cap)
				out[n++] = '/';
			while (s < e && n + 1 < cap)
				out[n++] = args[s++];
		}
		i = e;
	}
	out[n] = 0;
	return n;
}

static uint32_t root_cells(const void *fdt, const char *name, uint32_t absent)
{
	uint32_t len;
	const uint8_t *p = fdt_prop(fdt, "/", name, &len);
	return p && len == 4 ? be32(p) : absent;
}

uint64_t fdt_memory_size(const void *fdt)
{
	uint32_t a = root_cells(fdt, "#address-cells", 2), s = root_cells(fdt, "#size-cells", 1);
	uint32_t len;
	const uint8_t *reg = fdt_prop(fdt, "/memory", "reg", &len);
	if (!reg || a > 2 || !s || s > 2)
		return 0;
	uint32_t step = (a + s) * 4;
	uint64_t total = 0;
	for (uint32_t i = 0; len - i >= step; i += step) {
		const uint8_t *p = reg + i + a * 4;
		total += s == 2 ? (uint64_t)be32(p) << 32 | be32(p + 4) : be32(p);
	}
	return total;
}
