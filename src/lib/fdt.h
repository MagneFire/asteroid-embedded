#ifndef FDT_H
#define FDT_H
#include <stdbool.h>
#include <stdint.h>

/* Whether p points at a flattened device tree. */
bool fdt_is_valid(const void *fdt);
/* The property name of the node at path ("/" or "/chosen", one level
 * of nodes at most per component), its length in *len; NULL if absent. */
const void *fdt_prop(const void *fdt, const char *path, const char *name, uint32_t *len);
/* Whether a string-list property (compatible) holds s. */
bool fdt_strlist_has(const char *list, uint32_t len, const char *text);
/* The sizes in /memory's reg added up, 0 without it. */
uint64_t fdt_get_memory_size(const void *fdt);
/* The value of key= in a kernel command line (/chosen bootargs), up to
 * the next space, in out; its length, 0 if absent. A key given more than
 * once with different values gets them all, joined by '/'. */
unsigned fdt_get_bootarg(const char *args, uint32_t len, const char *key, char *out, unsigned cap);
#endif
