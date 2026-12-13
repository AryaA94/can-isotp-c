/*
 * libFuzzer target for libcan. The input bytes are copied straight into every
 * field of a can_signal_t and a can_frame_t, so NaN, infinities, huge values,
 * out-of-enum byte orders and oversized lengths all occur naturally.
 *
 * Invariants checked (abort() on violation):
 *   1. a failed call never modifies the frame;
 *   2. after a successful set_raw, get_raw returns the same bits;
 *   3. set_raw only changes bits inside the signal: writing the previous raw
 *      value back restores the original frame;
 *   4. validate()==OK is consistent with decode on a full 8-byte frame;
 *   5. bit_positions() succeeds exactly when validate() does, and returns
 *      `length` distinct bit numbers below 64.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/can.h"

typedef struct {
    uint16_t start_bit;
    uint8_t  length;
    uint8_t  byte_order_raw;
    uint8_t  is_signed; /* the compiler pads up to the first double */
    double   factor, offset, min, max, physical;
    uint64_t raw;
    uint32_t id;
    uint8_t  extended, dlc;
    uint8_t  data[8];
} fuzz_input_t;

#define CHECK(c) do { if (!(c)) abort(); } while (0)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    fuzz_input_t in;
    memset(&in, 0, sizeof in);
    memcpy(&in, data, size < sizeof in ? size : sizeof in);

    can_signal_t sig;
    memset(&sig, 0, sizeof sig);
    sig.start_bit = in.start_bit;
    sig.length    = in.length;
    /* byte order bytes are taken as-is, including values outside the enum */
    int bo = (int)in.byte_order_raw;
    memcpy(&sig.byte_order, &bo, sizeof sig.byte_order);
    sig.is_signed = (in.is_signed & 1U) != 0U;
    sig.factor = in.factor;
    sig.offset = in.offset;
    sig.min    = in.min;
    sig.max    = in.max;

    can_frame_t f;
    memset(&f, 0, sizeof f);
    f.id       = in.id;
    f.extended = (in.extended & 1U) != 0U;
    f.dlc      = in.dlc; /* may be > 8 */
    memcpy(f.data, in.data, sizeof in.data); /* the rest of the 64-byte buffer stays zero */
    const can_frame_t original = f;

    const can_status_t vs = can_signal_validate(&sig);

    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    uint8_t      npos = 77;
    can_status_t ps   = can_signal_bit_positions(&sig, pos, &npos);
    CHECK((ps == CAN_OK) == (vs == CAN_OK));
    if (ps == CAN_OK) {
        CHECK(npos == sig.length);
        uint64_t seen = 0;
        for (uint8_t k = 0; k < npos; k++) {
            CHECK(pos[k] < 64U);
            CHECK(((seen >> pos[k]) & 1U) == 0U); /* all distinct */
            seen |= UINT64_C(1) << pos[k];
        }
    } else {
        CHECK(npos == 77U); /* untouched on error */
    }

    double       phys = 12345.0;
    can_status_t st   = can_signal_decode(&f, &sig, &phys);
    CHECK(memcmp(&f, &original, sizeof f) == 0); /* decode never writes */
    if (st != CAN_OK) {
        CHECK(phys == 12345.0); /* output untouched on error */
    }
    if (vs == CAN_OK && f.dlc == 8U && can_frame_validate(&f) == CAN_OK) {
        CHECK(st == CAN_OK);
    }
    if (vs != CAN_OK && can_frame_validate(&f) == CAN_OK) {
        CHECK(st == CAN_ERR_INVALID_SIGNAL);
    }

    uint64_t bits = 0xABCDU;
    st            = can_signal_get_raw(&f, &sig, &bits);
    if (st != CAN_OK) {
        CHECK(bits == 0xABCDU);
    }

    st = can_signal_encode(&f, &sig, in.physical);
    if (st != CAN_OK) {
        CHECK(memcmp(&f, &original, sizeof f) == 0);
    }
    f = original;

    st = can_signal_set_raw(&f, &sig, in.raw);
    if (st != CAN_OK) {
        CHECK(memcmp(&f, &original, sizeof f) == 0);
    } else {
        uint64_t back = 0;
        CHECK(can_signal_get_raw(&f, &sig, &back) == CAN_OK);
        CHECK(back == in.raw);
        uint64_t prev = 0;
        CHECK(can_signal_get_raw(&original, &sig, &prev) == CAN_OK);
        CHECK(can_signal_set_raw(&f, &sig, prev) == CAN_OK);
        CHECK(memcmp(&f, &original, sizeof f) == 0);
    }
    return 0;
}
