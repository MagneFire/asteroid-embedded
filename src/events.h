/* Boot and charger history in the kv store. */
#ifndef EVENTS_H
#define EVENTS_H
#include <stdbool.h>
#include <stdint.h>

void events_poll(uint32_t now);
void events_append(char *buf, unsigned cap, const char *line);
/* The history as loaded and noted since, empty before the store is read. */
const char *events_get_text(void);
/* A line of it for a fault kept for the next boot: "<time> fault ...". */
bool events_is_fault(const char *line);
void events_note(const char *what);
/* Before a reset the watch does itself. */
void events_flush(void);
uint32_t events_get_next_ms(uint32_t now);
#endif
