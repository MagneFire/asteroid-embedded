#ifndef QCOM_COMPOSE_H
#define QCOM_COMPOSE_H
#include <stdbool.h>

/* Waits for the Adreno frame gpu_draw_end started; false if it did not
 * finish. */
bool qcom_compose_settle(void);
#endif
