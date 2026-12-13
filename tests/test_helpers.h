#ifndef TEST_HELPERS_H
#define TEST_HELPERS_H

#include <string.h>
#include "libcan/can.h"

/* Build a signal with no [min,max] limit (min == max == 0). */
static inline can_signal_t make_sig(uint16_t start, uint8_t len, can_byte_order_t order,
                                    bool is_signed, double factor, double offset)
{
    can_signal_t s;
    memset(&s, 0, sizeof s);
    s.start_bit  = start;
    s.length     = len;
    s.byte_order = order;
    s.is_signed  = is_signed;
    s.factor     = factor;
    s.offset     = offset;
    return s;
}

/* Frame with the given dlc, data filled with `fill`. */
static inline can_frame_t make_frame(uint8_t dlc, uint8_t fill)
{
    can_frame_t f;
    memset(&f, 0, sizeof f);
    f.id  = 0x123U;
    f.dlc = dlc;
    memset(f.data, fill, sizeof f.data);
    return f;
}

#endif
