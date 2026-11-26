/* The LPS22HH barometer on beluga's IOM0, with the touch controller,
 * read one conversion at a time. */
#ifndef LPS22HH_H
#define LPS22HH_H
#include <stdbool.h>
#include <stdint.h>

/* The chip's own unit: 1/4096 hPa. */
#define LPS22HH_PER_HPA 4096

/* Starts a conversion; false while the chip does not answer or is not
 * there. The first one asks for its ID, again until it answers. */
bool lps22hh_start(void);
/* The conversion started last, once done; false until then. */
bool lps22hh_read(int32_t *pressure);
/* The chip was put to sleep behind the driver: it starts over. */
void lps22hh_lost(void);
void lps22hh_status(say_fn say);
#endif
