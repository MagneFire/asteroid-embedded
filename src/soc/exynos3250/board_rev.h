#ifndef BOARD_REV_H
#define BOARD_REV_H
#include <stdbool.h>

#define BOARD_REV_STRAPS 4
#define BOARD_REV_NEO    8

unsigned board_rev(const unsigned level[BOARD_REV_STRAPS]);
#endif
