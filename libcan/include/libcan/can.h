/**
 * @file can.h
 * @brief Embedded-style CAN signal decode/encode (classic CAN, 8-byte payload) and the
 * frame type shared with ISO-TP, which also carries CAN FD frames of up to 64 bytes.
 *
 * Conventions (follows common embedded C practices; MISRA C compliance is NOT
 * claimed):
 *   - C11, fixed-width integer types, no dynamic allocation, no recursion.
 *   - Every function returns a can_status_t; results come back via out-params.
 *   - On any error, outputs are left unmodified.
 */
#ifndef LIBCAN_CAN_H
#define LIBCAN_CAN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum payload of a classic CAN frame, in bytes. */
#define CAN_MAX_DLC 8U
/** Maximum payload of a CAN FD frame, in bytes. */
#define CAN_FD_MAX_DLC 64U
/** Largest 11-bit (standard) identifier. */
#define CAN_MAX_STD_ID 0x7FFU
/** Largest 29-bit (extended) identifier. */
#define CAN_MAX_EXT_ID 0x1FFFFFFFU

typedef enum {
    CAN_OK = 0,
    CAN_ERR_NULL_ARG,       /**< a required pointer argument was NULL */
    CAN_ERR_INVALID_FRAME,  /**< illegal dlc for the frame type or identifier too large for its format */
    CAN_ERR_INVALID_SIGNAL, /**< signal definition is malformed or does not fit in 8 bytes */
    CAN_ERR_DLC_TOO_SHORT,  /**< frame dlc is too small to hold the signal's bits */
    CAN_ERR_OUT_OF_RANGE    /**< value does not fit the signal's bit width or [min,max] */
} can_status_t;

/**
 * A CAN frame. `dlc` is the number of valid data bytes (not the 4-bit DLC code).
 * Classic frame (fd == false): dlc 0..8. CAN FD frame (fd == true): dlc 0..8, 12, 16, 20, 24,
 * 32, 48 or 64. `brs` may only be set on an FD frame. Bytes of `data` past `dlc` are ignored. The signal functions below handle
 * classic frames only; they reject an FD frame with CAN_ERR_INVALID_FRAME.
 */
typedef struct {
    uint32_t id;       /**< 11-bit or 29-bit identifier */
    bool     extended; /**< true: 29-bit identifier */
    bool     fd;       /**< true: CAN FD frame */
    bool     brs;      /**< CAN FD bit-rate switch: data phase at the faster rate (only with fd) */
    uint8_t  dlc;      /**< number of valid data bytes, see above */
    uint8_t  data[CAN_FD_MAX_DLC];
} can_frame_t;

/** True if `len` is a payload length a CAN FD frame can have: 0..8, 12, 16, 20, 24, 32, 48, 64. */
bool can_fd_length_valid(uint8_t len);

/** Smallest legal CAN FD payload length that is >= len (len itself if len <= 8); 0 if len > 64. */
uint8_t can_fd_length_round_up(uint8_t len);

/** Widest signal supported, in bits. */
#define CAN_SIGNAL_MAX_BITS 64U

typedef enum {
    CAN_BYTE_ORDER_INTEL    = 0, /**< DBC "@1": little-endian, start bit is the LSB */
    CAN_BYTE_ORDER_MOTOROLA = 1  /**< DBC "@0": big-endian, start bit is the MSB */
} can_byte_order_t;

/**
 * Signal definition, using DBC conventions:
 *   physical = raw * factor + offset
 * Bit numbering is DBC numbering: bit n lives in byte n/8, at bit n%8 of that
 * byte (bit 0 of a byte is its least significant bit).
 * If min == max, the signal has no [min,max] limit (DBC writes this as [0|0]).
 */
typedef struct {
    uint16_t         start_bit;  /**< 0..63; meaning depends on byte_order */
    uint8_t          length;     /**< 1..64 bits */
    can_byte_order_t byte_order;
    bool             is_signed;  /**< two's-complement when true */
    double           factor;     /**< must be finite and non-zero */
    double           offset;     /**< must be finite */
    double           min;        /**< physical minimum; must be finite */
    double           max;        /**< physical maximum; must be finite, >= min */
} can_signal_t;

/** Human-readable name of a status code. Never returns NULL. */
const char *can_strerror(can_status_t status);

/** Check dlc <= 8 and that the identifier fits its format. */
can_status_t can_frame_validate(const can_frame_t *frame);

/**
 * Where a signal's bits live: out[k] is the DBC bit number (byte*8 + bit-in-byte)
 * of the k-th least-significant bit of the signal; *count = sig->length.
 * Useful for diagrams and debugging. Errors: NULL_ARG, INVALID_SIGNAL.
 */
can_status_t can_signal_bit_positions(const can_signal_t *sig,
                                      uint16_t out[CAN_SIGNAL_MAX_BITS], uint8_t *count);

/** Check a signal definition on its own (independent of any frame). */
can_status_t can_signal_validate(const can_signal_t *sig);

/**
 * Extract the signal's raw bits, zero-extended into *bits (no sign handling).
 * Errors: NULL_ARG, INVALID_FRAME, INVALID_SIGNAL, DLC_TOO_SHORT.
 */
can_status_t can_signal_get_raw(const can_frame_t *frame, const can_signal_t *sig,
                                uint64_t *bits);

/**
 * Write raw bits into the signal's position; other bits of the frame are kept.
 * bits must fit in sig->length bits (two's-complement pattern for signed).
 * Errors: as get_raw, plus OUT_OF_RANGE. On error the frame is unchanged.
 */
can_status_t can_signal_set_raw(can_frame_t *frame, const can_signal_t *sig, uint64_t bits);

/**
 * Decode to a physical value: raw * factor + offset (sign-extended if signed).
 * The [min,max] limit is NOT enforced on decode (same as cantools).
 */
can_status_t can_signal_decode(const can_frame_t *frame, const can_signal_t *sig, double *physical);

/**
 * Encode a physical value: raw = rint((physical - offset) / factor), i.e.
 * round-half-to-even. Errors if physical is NaN/inf, outside [min,max] (when a
 * limit is defined), or the raw value does not fit the bit width.
 * Errors: as set_raw. On error the frame is unchanged.
 */
can_status_t can_signal_encode(can_frame_t *frame, const can_signal_t *sig, double physical);

#ifdef __cplusplus
}
#endif

#endif /* LIBCAN_CAN_H */
