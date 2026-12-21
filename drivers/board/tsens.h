/*
 * Shared TSENS v2 reader (implemented in drivers/board/tsens_read.inc,
 * included only by drivers/board/thermal.c).
 */
#ifndef _HAKIOS_TSENS_H
#define _HAKIOS_TSENS_H

#include <stdbool.h>
#include <stdint.h>

void hakios_tsens_init(void);
bool hakios_tsens_hottest_group(unsigned group, int32_t *tenths, bool *raw_peak);

#endif
