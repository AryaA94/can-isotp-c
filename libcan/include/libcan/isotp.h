/**
 * @file isotp.h
 * @brief ISO-TP (ISO 15765-2 style) transport for classic CAN and CAN FD: single-frame and
 *        multi-frame segmentation / reassembly with flow control.
 *
 * Scope: normal, extended and mixed addressing (see isotp_addressing_t), messages of 1 to
 * 2^32 - 1 bytes (lengths above 4095 use the 32-bit length escape in the first frame), classic
 * CAN frames (8 bytes) and CAN FD frames of up to 64 bytes. cfg.tx_dl picks the frame size this
 * link sends (8 = classic, the default); received frames of either kind are always accepted. The
 * receive buffer the caller provides limits what can be received. With cfg.tx_confirm the caller
 * reports each frame actually sent (isotp_tx_confirm) and the N_As / N_Ar timers apply. cfg.brs sets the CAN FD
 * bit-rate-switch flag on sent frames (the flag only: nothing here models bit timing). Written from public
 * descriptions of the protocol, not from the (paid) standard text. Cross-checked against the
 * python-can-isotp library (scripts/crosscheck_isotp.py); not tested on real hardware or
 * against a commercial diagnostic stack.
 *
 * Same style as can.h: no dynamic allocation, no recursion, every function
 * returns a status code. The link is driven by the caller:
 *   - isotp_on_frame(): feed every received CAN frame
 *   - isotp_poll():     ask for the next frame to transmit and run timers
 * Time is a free-running 32-bit millisecond counter supplied by the caller
 * (wrap-around safe).
 */
#ifndef LIBCAN_ISOTP_H
#define LIBCAN_ISOTP_H

#include "libcan/can.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISOTP_FF_DL_12BIT_MAX 4095U /**< largest length the 12-bit first-frame field holds; longer uses the escape */
#define ISOTP_SF_MAX_DATA 7U    /**< largest single-frame payload on classic CAN */
#define ISOTP_DL_CLASSIC 8U     /**< cfg.tx_dl for classic CAN frames (the default) */
#define ISOTP_FUNC_MAX 62U      /**< largest functional request: one single frame of 64 bytes */

typedef enum {
    ISOTP_OK = 0,
    ISOTP_ERR_NULL_ARG,
    ISOTP_ERR_INVALID_CONFIG,
    ISOTP_ERR_BUSY,            /**< isotp_send() while a send is in progress */
    ISOTP_ERR_INVALID_LENGTH,  /**< message length 0, or output buffer too small */
    ISOTP_ERR_INVALID_FRAME,   /**< malformed frame: bad PCI, dlc too short, bad length field */
    ISOTP_ERR_WRONG_SN,        /**< consecutive frame out of sequence; reception aborted */
    ISOTP_ERR_TIMEOUT_BS,      /**< sender: no flow control frame in time; send aborted */
    ISOTP_ERR_TIMEOUT_CR,      /**< receiver: no consecutive frame in time; reception aborted */
    ISOTP_ERR_RX_OVERFLOW,     /**< incoming message larger than our buffer (we sent FC overflow) */
    ISOTP_ERR_RX_OVERRUN,      /**< a message arrived while the previous one was not yet read */
    ISOTP_ERR_PEER_OVERFLOW,   /**< peer answered our first frame with FC overflow; send aborted */
    ISOTP_ERR_WFT_EXCEEDED,    /**< peer sent too many consecutive FC wait frames; send aborted */
    ISOTP_ERR_INVALID_FS,      /**< FC with a reserved flow status; send aborted */
    ISOTP_ERR_NO_MESSAGE,      /**< isotp_receive() with nothing to read */
    ISOTP_ERR_TIMEOUT_AS,      /**< sender: a data frame was not confirmed sent within N_As; send aborted */
    ISOTP_ERR_TIMEOUT_AR,      /**< receiver: a flow control frame was not confirmed within N_Ar; reception aborted */
    ISOTP_ERR_NOT_PENDING,     /**< isotp_tx_confirm() with no frame waiting for confirmation */
    ISOTP_ERR_UNEXP_PDU        /**< a SF or FF replaced a reception in progress; the old message is lost, the new one is accepted */
} isotp_status_t;

/**
 * Where the ISO-TP header starts in a frame.
 *  - NORMAL:   byte 0 is the protocol control byte (the CAN id alone addresses the link).
 *  - EXTENDED: byte 0 is a target address; the receiver only takes frames whose byte 0 is rx_addr.
 *  - MIXED:    byte 0 is an address extension, the same value in both directions (tx_addr == rx_addr).
 * With EXTENDED or MIXED every frame carries one data byte less (a classic single frame holds 6).
 */
typedef enum { ISOTP_ADDR_NORMAL = 0, ISOTP_ADDR_EXTENDED, ISOTP_ADDR_MIXED } isotp_addressing_t;

typedef struct {
    uint32_t tx_id;       /**< CAN id we transmit on */
    uint32_t rx_id;       /**< CAN id we listen on (must differ from tx_id, except in EXTENDED
                               addressing with different tx_addr and rx_addr) */
    bool     extended;    /**< both ids are 29-bit */
    uint8_t  block_size;  /**< BS we advertise in our FC frames (0 = send everything) */
    uint8_t  stmin;       /**< STmin we advertise: 0..0x7F ms, or 0xF1..0xF9 = 100..900 us */
    uint32_t n_bs_ms;     /**< sender: max wait for a FC frame */
    uint32_t n_cr_ms;     /**< receiver: max wait between consecutive frames */
    bool     tx_confirm;  /**< wait for isotp_tx_confirm() after every frame (enables N_As / N_Ar) */
    uint32_t n_as_ms;     /**< with tx_confirm: max time for a data frame (SF/FF/CF) to be confirmed sent */
    uint32_t n_ar_ms;     /**< with tx_confirm: max time for a flow control frame to be confirmed sent */
    uint8_t  wft_max;     /**< sender: max consecutive FC "wait" frames tolerated */
    bool     pad_enabled; /**< pad every frame to 8 bytes with pad_byte */
    uint8_t  pad_byte;    /**< also fills the padding CAN FD frames need to reach a legal length */
    uint8_t  tx_dl;       /**< frame data length this link sends: 8 (classic) or 12, 16, 20, 24, 32, 48, 64 (CAN FD) */
    bool     brs;         /**< set the bit-rate-switch flag on every frame sent (CAN FD links only) */
    isotp_addressing_t addressing; /**< NORMAL (default), EXTENDED or MIXED */
    uint8_t  tx_addr;     /**< EXTENDED: target address we write in byte 0; MIXED: address extension */
    uint8_t  rx_addr;     /**< byte 0 a received frame must carry (EXTENDED: our own address) */
    /* Functional (one-to-many) addressing, with any addressing mode. Functional messages are single
     * frames; they have their own receive buffer, so they never disturb a physical transfer.
     * NORMAL: only the id tells them apart. MIXED: same address extension byte, own functional id.
     * EXTENDED: byte 0 is func_tx_addr / func_rx_addr (the functional target address); the functional
     * id may equal the physical one when that address byte differs from tx_addr / rx_addr. */
    bool     func_tx;     /**< allow isotp_send_functional(), sent on func_tx_id */
    uint32_t func_tx_id;  /**< e.g. 0x7DF, or 0x18DB<target><source> */
    bool     func_rx;     /**< accept functional single frames on func_rx_id */
    uint32_t func_rx_id;  /**< must differ from rx_id, except EXTENDED with func_rx_addr != rx_addr */
    uint8_t  func_tx_addr; /**< EXTENDED only: byte 0 of a functional message we send */
    uint8_t  func_rx_addr; /**< EXTENDED only: byte 0 of a functional message we accept */
} isotp_config_t;

typedef enum { ISOTP_TX_IDLE = 0, ISOTP_TX_SEND_SF, ISOTP_TX_SEND_FF, ISOTP_TX_WAIT_FC,
               ISOTP_TX_SEND_CF } isotp_tx_state_t;
typedef enum { ISOTP_RX_IDLE = 0, ISOTP_RX_RECEIVING, ISOTP_RX_COMPLETE } isotp_rx_state_t;

/** Link state. Fields after `cfg` are private: use the functions below. */
typedef struct {
    isotp_config_t   cfg;
    isotp_tx_state_t tx_state;
    const uint8_t   *tx_data;  /**< caller's buffer, must stay valid until the send ends */
    uint32_t         tx_len, tx_off;
    uint8_t          tx_sn, tx_bs, tx_bs_left, tx_stmin_ms, tx_wft;
    uint32_t         tx_deadline, tx_next_cf;
    uint64_t         now_us, tx_next_cf_us; /**< the clock of the current call; STmin gate in microseconds */
    uint32_t         tx_stmin_us;
    bool             us_clock;             /**< the last call used a _us function */
    isotp_rx_state_t rx_state;
    uint8_t         *rx_buf;
    uint32_t         rx_cap, rx_len, rx_off;
    uint8_t          rx_sn, rx_block;
    uint8_t          rx_dl; /**< frame data length of the first frame of the message being received */
    uint32_t         rx_deadline;
    bool             fc_pending;
    uint8_t          fc_status;
    uint8_t          in_flight;        /**< with tx_confirm: 0 none, 1 data frame, 2 flow control frame */
    uint32_t         confirm_deadline; /**< N_As or N_Ar deadline of the frame in flight */
    bool             tx_func;          /**< the message being sent is functional (func_tx_id) */
    bool             rx_fd;            /**< CAN FD flag of the first frame of the message being received */
    bool             func_ready;       /**< a functional message is waiting to be read */
    uint8_t          func_len;
    uint8_t          func_buf[ISOTP_FUNC_MAX];
} isotp_link_t;

const char *isotp_strerror(isotp_status_t status);

/** Fill `cfg` with defaults: BS 0, STmin 0, N_Bs = N_Cr = 1000 ms, WFTmax 10, padding with 0xCC. */
isotp_status_t isotp_config_default(isotp_config_t *cfg, uint32_t tx_id, uint32_t rx_id);

/** Validate cfg and bind the receive buffer (rx_cap >= 1 bytes; longer messages are refused). */
isotp_status_t isotp_init(isotp_link_t *link, const isotp_config_t *cfg, uint8_t *rx_buf,
                          uint32_t rx_cap);

/**
 * Start sending a message of 1 to 2^32 - 1 bytes. The data is NOT copied: keep the buffer
 * valid and unchanged until isotp_tx_busy() is false. Errors: NULL_ARG, INVALID_LENGTH, BUSY,
 * checked in that order (a bad length is reported even while a send is in progress).
 */
isotp_status_t isotp_send(isotp_link_t *link, const uint8_t *data, uint32_t len, uint32_t now_ms);

/**
 * Feed one received CAN frame. Frames for other ids, or (EXTENDED / MIXED) with another address
 * byte, are ignored (returns ISOTP_OK). While a message is being received, frames of the other
 * format (classic vs CAN FD) are ignored too: they neither end that message nor join it.
 * Protocol violations abort the affected transfer and return the matching error.
 */
isotp_status_t isotp_on_frame(isotp_link_t *link, const can_frame_t *frame, uint32_t now_ms);

/**
 * Run timers and fetch the next frame to transmit, if any (*have_frame tells).
 * At most one frame per call. Timeouts are reported through the return value
 * (TIMEOUT_BS / TIMEOUT_CR); the affected transfer is aborted.
 */
isotp_status_t isotp_poll(isotp_link_t *link, uint32_t now_ms, can_frame_t *out, bool *have_frame);

/** Copy a completed message into `out` and free the receive buffer. */
isotp_status_t isotp_receive(isotp_link_t *link, uint8_t *out, uint32_t out_cap, uint32_t *len);

/**
 * With cfg.tx_confirm: the frame most recently returned by isotp_poll() has been sent on the bus
 * (call it from the CAN driver's transmit-complete event). Until then the link hands out no
 * further frame; N_Bs, N_Cr and STmin count from this moment. If the confirmation does not come
 * within N_As (data frame) or N_Ar (flow control), isotp_poll() aborts the transfer with
 * TIMEOUT_AS / TIMEOUT_AR and a late confirmation gets NOT_PENDING. Errors: NULL_ARG, NOT_PENDING.
 */
isotp_status_t isotp_tx_confirm(isotp_link_t *link, uint32_t now_ms);

/* Microsecond clock. The same functions with a 64-bit time in microseconds: STmin values 0xF1..0xF9 are
 * then honoured exactly (100..900 us); the millisecond timers (N_Bs, N_Cr, N_As, N_Ar) run from the same
 * clock. Use one time base per link: either the ms functions or the _us functions. */
isotp_status_t isotp_poll_us(isotp_link_t *link, uint64_t now_us, can_frame_t *out, bool *have_frame);
isotp_status_t isotp_on_frame_us(isotp_link_t *link, const can_frame_t *frame, uint64_t now_us);
isotp_status_t isotp_tx_confirm_us(isotp_link_t *link, uint64_t now_us);

/**
 * Send a functional (one-to-many) request on cfg.func_tx_id. Only a message that fits one single
 * frame is allowed (7 bytes on classic CAN, up to 62 on CAN FD). Errors: NULL_ARG, INVALID_CONFIG
 * (func_tx off), INVALID_LENGTH, BUSY. The data is not copied (as isotp_send).
 */
isotp_status_t isotp_send_functional(isotp_link_t *link, const uint8_t *data, uint32_t len, uint32_t now_ms);

/** Copy a received functional message into `out` (as isotp_receive, for the functional buffer). */
isotp_status_t isotp_receive_functional(isotp_link_t *link, uint8_t *out, uint32_t out_cap, uint32_t *len);

/** True if a functional message is waiting to be read. */
bool isotp_func_rx_ready(const isotp_link_t *link);

/** True while a message is being sent (with tx_confirm: until its last frame is confirmed). */
bool isotp_tx_busy(const isotp_link_t *link);

/** True if a complete message is waiting to be read. */
bool isotp_rx_ready(const isotp_link_t *link);

#ifdef __cplusplus
}
#endif

#endif /* LIBCAN_ISOTP_H */
