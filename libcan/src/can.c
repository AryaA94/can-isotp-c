#include "libcan/can.h"

#include <math.h>
#include <stddef.h>

const char *can_strerror(can_status_t status)
{
    switch (status) {
    case CAN_OK:                  return "ok";
    case CAN_ERR_NULL_ARG:        return "null argument";
    case CAN_ERR_INVALID_FRAME:   return "invalid frame";
    case CAN_ERR_INVALID_SIGNAL:  return "invalid signal definition";
    case CAN_ERR_DLC_TOO_SHORT:   return "frame dlc too short for signal";
    case CAN_ERR_OUT_OF_RANGE:    return "value out of range";
    default:                      return "unknown status";
    }
}

static const uint8_t fd_lengths[] = {12U, 16U, 20U, 24U, 32U, 48U, CAN_FD_MAX_DLC};

bool can_fd_length_valid(uint8_t len)
{
    if (len <= CAN_MAX_DLC) {
        return true;
    }
    for (size_t i = 0U; i < sizeof fd_lengths; i++) {
        if (len == fd_lengths[i]) {
            return true;
        }
    }
    return false;
}

uint8_t can_fd_length_round_up(uint8_t len)
{
    if (len <= CAN_MAX_DLC) {
        return len;
    }
    for (size_t i = 0U; i < sizeof fd_lengths; i++) {
        if (len <= fd_lengths[i]) {
            return fd_lengths[i];
        }
    }
    return 0U;
}

can_status_t can_frame_validate(const can_frame_t *frame)
{
    if (frame == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    if (frame->fd ? !can_fd_length_valid(frame->dlc) : (frame->dlc > CAN_MAX_DLC || frame->brs)) {
        return CAN_ERR_INVALID_FRAME;
    }
    const uint32_t max_id = frame->extended ? CAN_MAX_EXT_ID : CAN_MAX_STD_ID;
    if (frame->id > max_id) {
        return CAN_ERR_INVALID_FRAME;
    }
    return CAN_OK;
}

/* ------------------------------------------------------------------------ */
/* Layout: where each bit of a signal lives inside the 64-bit payload.       */
/*                                                                          */
/* pos[k] is the DBC bit number (byte*8 + bit-in-byte) holding the k-th      */
/* least-significant bit of the signal. Decode and encode only use this      */
/* table, so byte order is handled in exactly one place.                     */
/* ------------------------------------------------------------------------ */

static uint64_t width_mask(uint8_t length)
{
    return (length >= 64U) ? UINT64_MAX : ((UINT64_C(1) << length) - 1U);
}

/* Fills pos[0..length-1]; *bytes_needed = smallest dlc that holds the signal. */
static can_status_t build_layout(const can_signal_t *sig, uint16_t pos[CAN_SIGNAL_MAX_BITS],
                                 uint8_t *bytes_needed)
{
    if (sig->length < 1U || sig->length > CAN_SIGNAL_MAX_BITS) {
        return CAN_ERR_INVALID_SIGNAL;
    }
    if (sig->start_bit >= (CAN_MAX_DLC * 8U)) {
        return CAN_ERR_INVALID_SIGNAL;
    }

    uint16_t highest = 0U;

    switch (sig->byte_order) {
    case CAN_BYTE_ORDER_INTEL:
        /* Straight line upward from the LSB at start_bit. */
        if ((uint32_t)sig->start_bit + sig->length > (CAN_MAX_DLC * 8U)) {
            return CAN_ERR_INVALID_SIGNAL;
        }
        for (uint8_t k = 0U; k < sig->length; k++) {
            pos[k] = (uint16_t)(sig->start_bit + k);
        }
        highest = (uint16_t)(sig->start_bit + sig->length - 1U);
        break;
    case CAN_BYTE_ORDER_MOTOROLA: {
        /* start_bit is the MSB. Walk toward the LSB: bit-1 inside a byte, and
         * from bit 0 of a byte jump to bit 7 of the next byte (+15). */
        uint16_t p = sig->start_bit;
        for (uint8_t j = 0U; j < sig->length; j++) {
            if (p >= (CAN_MAX_DLC * 8U)) {
                return CAN_ERR_INVALID_SIGNAL; /* walked off the 8-byte payload */
            }
            pos[sig->length - 1U - j] = p;
            if (p > highest) {
                highest = p;
            }
            p = ((p % 8U) == 0U) ? (uint16_t)(p + 15U) : (uint16_t)(p - 1U);
        }
        break;
    }
    default:
        return CAN_ERR_INVALID_SIGNAL;
    }

    *bytes_needed = (uint8_t)((highest / 8U) + 1U);
    return CAN_OK;
}

can_status_t can_signal_validate(const can_signal_t *sig)
{
    if (sig == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    if (!isfinite(sig->factor) || sig->factor == 0.0 || !isfinite(sig->offset) ||
        !isfinite(sig->min) || !isfinite(sig->max) || sig->min > sig->max) {
        return CAN_ERR_INVALID_SIGNAL;
    }
    uint16_t pos[CAN_SIGNAL_MAX_BITS];
    uint8_t  need = 0U;
    return build_layout(sig, pos, &need);
}

can_status_t can_signal_bit_positions(const can_signal_t *sig,
                                      uint16_t out[CAN_SIGNAL_MAX_BITS], uint8_t *count)
{
    if (sig == NULL || out == NULL || count == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    can_status_t st = can_signal_validate(sig);
    if (st != CAN_OK) {
        return st;
    }
    uint16_t pos[CAN_SIGNAL_MAX_BITS];
    uint8_t  need = 0U;
    st            = build_layout(sig, pos, &need);
    if (st != CAN_OK) {
        return st;
    }
    for (uint8_t k = 0U; k < sig->length; k++) {
        out[k] = pos[k];
    }
    *count = sig->length;
    return CAN_OK;
}

/* Shared front half of get/set: validates everything and builds the layout. */
static can_status_t prepare(const can_frame_t *frame, const can_signal_t *sig,
                            uint16_t pos[CAN_SIGNAL_MAX_BITS])
{
    can_status_t st = can_frame_validate(frame);
    if (st != CAN_OK) {
        return st;
    }
    if (frame->fd) {
        return CAN_ERR_INVALID_FRAME; /* signals are defined for classic 8-byte frames only */
    }
    st = can_signal_validate(sig);
    if (st != CAN_OK) {
        return st;
    }
    uint8_t need = 0U;
    st = build_layout(sig, pos, &need);
    if (st != CAN_OK) {
        return st;
    }
    if (need > frame->dlc) {
        return CAN_ERR_DLC_TOO_SHORT;
    }
    return CAN_OK;
}

can_status_t can_signal_get_raw(const can_frame_t *frame, const can_signal_t *sig, uint64_t *bits)
{
    if (frame == NULL || sig == NULL || bits == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    can_status_t st = prepare(frame, sig, pos);
    if (st != CAN_OK) {
        return st;
    }
    uint64_t value = 0U;
    for (uint8_t k = 0U; k < sig->length; k++) {
        const uint16_t byte = (uint16_t)(pos[k] / 8U);
        const uint16_t bit  = (uint16_t)(pos[k] % 8U);
        if (byte >= CAN_MAX_DLC) { /* checked access; unreachable after validation */
            return CAN_ERR_INVALID_SIGNAL;
        }
        const uint64_t b = (uint64_t)((frame->data[byte] >> bit) & 1U);
        value |= b << k;
    }
    *bits = value;
    return CAN_OK;
}

can_status_t can_signal_set_raw(can_frame_t *frame, const can_signal_t *sig, uint64_t bits)
{
    if (frame == NULL || sig == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    can_status_t st = prepare(frame, sig, pos);
    if (st != CAN_OK) {
        return st;
    }
    if ((bits & ~width_mask(sig->length)) != 0U) {
        return CAN_ERR_OUT_OF_RANGE;
    }
    for (uint8_t k = 0U; k < sig->length; k++) {
        const uint16_t byte = (uint16_t)(pos[k] / 8U);
        const uint16_t bit  = (uint16_t)(pos[k] % 8U);
        const uint8_t  mask = (uint8_t)(1U << bit);
        if (((bits >> k) & 1U) != 0U) {
            frame->data[byte] = (uint8_t)(frame->data[byte] | mask);
        } else {
            frame->data[byte] = (uint8_t)(frame->data[byte] & (uint8_t)~mask);
        }
    }
    return CAN_OK;
}

can_status_t can_signal_decode(const can_frame_t *frame, const can_signal_t *sig, double *physical)
{
    if (physical == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    uint64_t     bits = 0U;
    can_status_t st   = can_signal_get_raw(frame, sig, &bits);
    if (st != CAN_OK) {
        return st;
    }
    if (sig->length < 1U || sig->length > CAN_SIGNAL_MAX_BITS) {
        return CAN_ERR_INVALID_SIGNAL; /* already excluded by validation; keeps the shift below obviously safe */
    }
    double raw;
    if (sig->is_signed && ((bits >> (sig->length - 1U)) & 1U) != 0U) {
        /* two's complement magnitude; avoids any signed-overflow or
         * implementation-defined unsigned->signed conversion */
        const uint64_t magnitude = ((~bits) + 1U) & width_mask(sig->length);
        raw = -(double)magnitude;
    } else {
        raw = (double)bits;
    }
    *physical = raw * sig->factor + sig->offset;
    return CAN_OK;
}

can_status_t can_signal_encode(can_frame_t *frame, const can_signal_t *sig, double physical)
{
    if (frame == NULL || sig == NULL) {
        return CAN_ERR_NULL_ARG;
    }
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    can_status_t st = prepare(frame, sig, pos);
    if (st != CAN_OK) {
        return st;
    }
    if (!isfinite(physical)) {
        return CAN_ERR_OUT_OF_RANGE;
    }
    if (sig->min != sig->max && (physical < sig->min || physical > sig->max)) {
        return CAN_ERR_OUT_OF_RANGE;
    }

    const double scaled = rint((physical - sig->offset) / sig->factor);
    double       lo;
    double       hi_exclusive;
    if (sig->is_signed) {
        hi_exclusive = ldexp(1.0, (int)sig->length - 1);
        lo           = -hi_exclusive;
    } else {
        lo           = 0.0;
        hi_exclusive = ldexp(1.0, (int)sig->length);
    }
    /* Written so that NaN fails the test. Range is checked BEFORE converting
     * to an integer: converting an out-of-range double to an integer is UB. */
    if (!(scaled >= lo && scaled < hi_exclusive)) {
        return CAN_ERR_OUT_OF_RANGE;
    }

    uint64_t bits;
    if (scaled >= 0.0) {
        bits = (uint64_t)scaled;
    } else {
        const uint64_t magnitude = (uint64_t)(-scaled);
        bits                     = ((~magnitude) + 1U) & width_mask(sig->length);
    }
    return can_signal_set_raw(frame, sig, bits);
}
