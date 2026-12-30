#ifndef A5XX_H
#define A5XX_H
#include <stdbool.h>

bool a5xx_resume(void) __attribute__((warn_unused_result));
void a5xx_suspend(void);
bool a5xx_is_ready(void);
#endif
