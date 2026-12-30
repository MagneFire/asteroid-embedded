/* Starts the BG coprocessor of the SDA429W watches with the firmware built
 * with this one. */
#ifndef BG_PIL_H
#define BG_PIL_H
#include <stdbool.h>

/* Resets the BG and has its app in the secure world, which the vendor's
 * partition holds, load it. Gives up after a few seconds at most, or right
 * away if the boot before this one stopped in here. */
int bg_pil_boot(void) __attribute__((warn_unused_result));
/* What the BG's own lines say. */
bool bg_pil_is_running(void);
#endif
