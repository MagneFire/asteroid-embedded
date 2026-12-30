/* The BG firmware's own parts and what they share. */
#ifndef BG_H
#define BG_H

#define VERSION_NAME "hoki-mcu"

/* The log's oldest text, not taken from it. */
unsigned log_peek(char *text, unsigned size);
void log_drop(unsigned count);
#endif
