/* Idle through the SDA429W's PSCI, and the memory-mapped timer that ends
 * a sleep on all of these chips. */
#ifndef PSCI_H
#define PSCI_H
#include "asteroid.h"

#define QTMR_CNTPCT_LO    (QTMR_FRAME0 + 0x00)
#define QTMR_CNTPCT_HI    (QTMR_FRAME0 + 0x04)
#define QTMR_CNTP_CVAL_LO (QTMR_FRAME0 + 0x20)
#define QTMR_CNTP_CVAL_HI (QTMR_FRAME0 + 0x24)
#define QTMR_CNTP_CTL     (QTMR_FRAME0 + 0x2c)

/* False if the secure world has no states to offer. */
bool psci_idle_init(void);
/* Waits for an interrupt or the deadline, with interrupts masked, in the
 * deepest state within *limit that the time left is worth, but no deeper
 * than IDLE_CORE until the core has collapsed once. IDLE_SYSTEM also needs
 * cluster, the caller's word that everything else is at rest, the display's
 * power domain off and the RPM ready, or it becomes IDLE_CLUSTER. Returns
 * the level the core slept at, IDLE_WFI if it kept its power, -EBUSY if an
 * interrupt came first, or -EIO if the secure world refused, which also
 * lowers *limit to IDLE_WFI. */
int psci_idle(uint64_t deadline, bool cluster, enum idle_level *limit);
/* Hands the wake-up sources and the time in system counter ticks to the
 * MPM, for a sleep through the RPM. False if it did not take them. */
bool mpm_arm(uint64_t wake_t) __attribute__((warn_unused_result));
#endif
