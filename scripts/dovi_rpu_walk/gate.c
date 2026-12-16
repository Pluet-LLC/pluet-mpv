// See test_dovi_rpu_shape.sh: the RPU check before libdovi, compiled
// verbatim from dovi_convert.c ("dovi p7 rpu check" region).
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AVERROR_INVALIDDATA (-1)

#include "dovi_rpu_check.inc"

int gate_check(const uint8_t *nal, size_t size)
{
    const char *why;
    return ff_dovi_p7_rpu_check(nal, size, &why) == 0;
}
