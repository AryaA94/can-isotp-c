#include "libcan/isotp.h"

#include <string.h>

/* PCI (protocol control information) type = high nibble of the first byte. */
#define PCI_SF 0x0U
#define PCI_FF 0x1U
#define PCI_CF 0x2U
#define PCI_FC 0x3U

#define FS_CTS 0x0U      /* flow status: clear to send */
#define FS_WAIT 0x1U     /* wait */
#define FS_OVERFLOW 0x2U /* receiver buffer too small */

#define IN_FLIGHT_NONE 0U /* with cfg.tx_confirm: what the last frame handed out was, until confirmed */
#define IN_FLIGHT_DATA 1U
#define IN_FLIGHT_FC 2U

/* Address bytes in front of the ISO-TP header: 0 (normal) or 1 (extended / mixed). */
static uint8_t addr_len(const isotp_config_t *cfg)
{
    return (cfg->addressing == ISOTP_ADDR_NORMAL) ? (uint8_t)0U : (uint8_t)1U;
}

/* Payload capacity of one frame whose data length (CAN_DL) is dl bytes, with a address bytes.
 * With dl == 8 and a == 0 these are the classic numbers (SF 7, FF 6, CF 7); larger CAN FD frames
 * use a 2-byte header for the SF and FF. Every address byte takes one payload byte. */
static uint8_t sf_capacity(uint8_t dl, uint8_t a)
{
    return (dl <= CAN_MAX_DLC) ? (uint8_t)(ISOTP_SF_MAX_DATA - a) : (uint8_t)(dl - 2U - a);
}

static uint8_t cf_capacity(uint8_t dl, uint8_t a)
{
    return (uint8_t)(dl - 1U - a);
}

/* A sender's frame size: classic 8, or a legal CAN FD length above it. */
static bool tx_dl_valid(uint8_t dl)
{
    return dl >= CAN_MAX_DLC && can_fd_length_valid(dl);
}

const char *isotp_strerror(isotp_status_t status)
{
    switch (status) {
    case ISOTP_OK:                 return "ok";
    case ISOTP_ERR_NULL_ARG:       return "null argument";
    case ISOTP_ERR_INVALID_CONFIG: return "invalid configuration";
    case ISOTP_ERR_BUSY:           return "send already in progress";
    case ISOTP_ERR_INVALID_LENGTH: return "invalid length";
    case ISOTP_ERR_INVALID_FRAME:  return "malformed frame";
    case ISOTP_ERR_WRONG_SN:       return "wrong sequence number";
    case ISOTP_ERR_TIMEOUT_BS:     return "timeout waiting for flow control";
    case ISOTP_ERR_TIMEOUT_CR:     return "timeout waiting for consecutive frame";
    case ISOTP_ERR_RX_OVERFLOW:    return "incoming message too large for buffer";
    case ISOTP_ERR_RX_OVERRUN:     return "previous message not yet read";
    case ISOTP_ERR_PEER_OVERFLOW:  return "peer reported buffer overflow";
    case ISOTP_ERR_WFT_EXCEEDED:   return "too many flow control wait frames";
    case ISOTP_ERR_INVALID_FS:     return "invalid flow status";
    case ISOTP_ERR_NO_MESSAGE:     return "no message";
    case ISOTP_ERR_TIMEOUT_AS:     return "timeout waiting for transmit confirmation (N_As)";
    case ISOTP_ERR_TIMEOUT_AR:     return "timeout waiting for flow control transmit confirmation (N_Ar)";
    case ISOTP_ERR_NOT_PENDING:    return "no frame waiting for confirmation";
    case ISOTP_ERR_UNEXP_PDU:      return "new message replaced a reception in progress";
    default:                       return "unknown status";
    }
}

/* ---- helpers ---------------------------------------------------------- */

/* Wrap-around safe "now >= deadline", valid while the two are < 2^31 ms apart. */
static bool time_reached(uint32_t now, uint32_t deadline)
{
    return (uint32_t)(now - deadline) < 0x80000000U;
}

static bool stmin_valid(uint8_t raw)
{
    return raw <= 0x7FU || (raw >= 0xF1U && raw <= 0xF9U);
}

/* 0x00..0x7F = ms; 0xF1..0xF9 = 100..900 us, rounded UP to 1 ms (we count in ms);
 * reserved values are treated as the maximum, 127 ms, as the protocol prescribes. */
static uint8_t stmin_to_ms(uint8_t raw)
{
    if (raw <= 0x7FU) {
        return raw;
    }
    if (raw >= 0xF1U && raw <= 0xF9U) {
        return 1U;
    }
    return 127U;
}

/* The same value in microseconds, for the _us entry points: 0xF1..0xF9 are exactly 100..900 us. */
static uint32_t stmin_to_us(uint8_t raw)
{
    if (raw >= 0xF1U && raw <= 0xF9U) {
        return (uint32_t)(raw - 0xF0U) * 100U;
    }
    return (uint32_t)stmin_to_ms(raw) * 1000U;
}

/* Build a frame of [address byte] + hdr_len + n bytes. The caller guarantees the total <= cfg.tx_dl.
 * Classic link (tx_dl == 8): padded to 8 bytes if pad_enabled, otherwise exactly hdr_len + n.
 * CAN FD link: rounded up to the next legal CAN FD length (frames of up to 8 bytes keep their
 * length unless pad_enabled asks for 8); the padding bytes are cfg.pad_byte. */
static void make_frame(const isotp_link_t *l, can_frame_t *f, const uint8_t *hdr, uint8_t hdr_len,
                       const uint8_t *payload, uint8_t n)
{
    const uint8_t a     = addr_len(&l->cfg);
    const uint8_t total = (uint8_t)(a + hdr_len + n);
    uint8_t       dlc;
    if (l->cfg.tx_dl <= CAN_MAX_DLC) {
        dlc = l->cfg.pad_enabled ? (uint8_t)CAN_MAX_DLC : total;
    } else {
        dlc = can_fd_length_round_up(total);
        if (l->cfg.pad_enabled && dlc < CAN_MAX_DLC) {
            dlc = (uint8_t)CAN_MAX_DLC;
        }
    }
    memset(f, 0, sizeof *f);
    /* only the functional message's own frame goes to func_tx_id; flow control always answers physically */
    const bool func = l->tx_func && (hdr[0] >> 4) != PCI_FC;
    f->id           = func ? l->cfg.func_tx_id : l->cfg.tx_id;
    f->extended = l->cfg.extended;
    f->fd       = l->cfg.tx_dl > CAN_MAX_DLC;
    f->brs      = f->fd && l->cfg.brs;
    f->dlc      = dlc;
    memset(f->data, l->cfg.pad_byte, dlc);
    /* address byte (overwritten by the header in normal addressing); EXTENDED functional: its own */
    f->data[0] = (func && l->cfg.addressing == ISOTP_ADDR_EXTENDED) ? l->cfg.func_tx_addr : l->cfg.tx_addr;
    memcpy(&f->data[a], hdr, hdr_len);
    if (n > 0U) {
        memcpy(&f->data[a + hdr_len], payload, n);
    }
}

/* ---- configuration and setup ----------------------------------------- */

isotp_status_t isotp_config_default(isotp_config_t *cfg, uint32_t tx_id, uint32_t rx_id)
{
    if (cfg == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    memset(cfg, 0, sizeof *cfg);
    cfg->tx_id       = tx_id;
    cfg->rx_id       = rx_id;
    cfg->extended    = false;
    cfg->block_size  = 0U;
    cfg->stmin       = 0U;
    cfg->n_bs_ms     = 1000U;
    cfg->n_cr_ms     = 1000U;
    cfg->n_as_ms     = 1000U;
    cfg->n_ar_ms     = 1000U;
    cfg->wft_max     = 10U;
    cfg->pad_enabled = true;
    cfg->pad_byte    = 0xCCU;
    cfg->tx_dl       = (uint8_t)ISOTP_DL_CLASSIC;
    return ISOTP_OK;
}

isotp_status_t isotp_init(isotp_link_t *link, const isotp_config_t *cfg, uint8_t *rx_buf,
                          uint32_t rx_cap)
{
    if (link == NULL || cfg == NULL || rx_buf == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    const uint32_t max_id = cfg->extended ? CAN_MAX_EXT_ID : CAN_MAX_STD_ID;
    /* one id may serve both directions only when the address byte tells them apart */
    const bool shared_id_ok = cfg->addressing == ISOTP_ADDR_EXTENDED && cfg->tx_addr != cfg->rx_addr;
    if (cfg->addressing > ISOTP_ADDR_MIXED ||
        (cfg->addressing == ISOTP_ADDR_MIXED && cfg->tx_addr != cfg->rx_addr)) {
        return ISOTP_ERR_INVALID_CONFIG;
    }
    /* functional addressing: the functional receive id must not shadow the physical one. Only EXTENDED
     * addressing can share the id (its address byte tells them apart). */
    const bool func_shared_ok = cfg->addressing == ISOTP_ADDR_EXTENDED && cfg->func_rx_addr != cfg->rx_addr;
    if ((cfg->func_tx && cfg->func_tx_id > max_id) ||
        (cfg->func_rx && (cfg->func_rx_id > max_id || (cfg->func_rx_id == cfg->rx_id && !func_shared_ok)))) {
        return ISOTP_ERR_INVALID_CONFIG;
    }
    if (cfg->tx_id > max_id || cfg->rx_id > max_id || (cfg->tx_id == cfg->rx_id && !shared_id_ok) ||
        !stmin_valid(cfg->stmin) || cfg->n_bs_ms == 0U || cfg->n_bs_ms > 0x7FFFFFFFU ||
        cfg->n_cr_ms == 0U || cfg->n_cr_ms > 0x7FFFFFFFU || rx_cap == 0U ||
        (cfg->tx_confirm && (cfg->n_as_ms == 0U || cfg->n_as_ms > 0x7FFFFFFFU || cfg->n_ar_ms == 0U ||
                             cfg->n_ar_ms > 0x7FFFFFFFU)) ||
        !tx_dl_valid(cfg->tx_dl) || (cfg->brs && cfg->tx_dl <= CAN_MAX_DLC)) {
        return ISOTP_ERR_INVALID_CONFIG;
    }
    memset(link, 0, sizeof *link);
    link->cfg     = *cfg;
    link->rx_buf  = rx_buf;
    link->rx_cap  = rx_cap;
    link->tx_state = ISOTP_TX_IDLE;
    link->rx_state = ISOTP_RX_IDLE;
    return ISOTP_OK;
}

bool isotp_tx_busy(const isotp_link_t *link)
{
    return link != NULL && (link->tx_state != ISOTP_TX_IDLE || link->in_flight == IN_FLIGHT_DATA);
}

bool isotp_func_rx_ready(const isotp_link_t *link)
{
    return link != NULL && link->func_ready;
}

bool isotp_rx_ready(const isotp_link_t *link)
{
    return link != NULL && link->rx_state == ISOTP_RX_COMPLETE;
}

/* ---- sending ----------------------------------------------------------- */

isotp_status_t isotp_send(isotp_link_t *link, const uint8_t *data, uint32_t len, uint32_t now_ms)
{
    (void)now_ms; /* timers start when the first frame is actually produced by poll */
    if (link == NULL || data == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (len == 0U) {
        return ISOTP_ERR_INVALID_LENGTH;
    }
    if (isotp_tx_busy(link)) {
        return ISOTP_ERR_BUSY;
    }
    link->tx_func  = false;
    link->tx_data  = data;
    link->tx_len   = len;
    link->tx_off   = 0U;
    link->tx_sn    = 0U;
    link->tx_wft   = 0U;
    link->tx_state = (len <= sf_capacity(link->cfg.tx_dl, addr_len(&link->cfg))) ? ISOTP_TX_SEND_SF
                                                                                 : ISOTP_TX_SEND_FF;
    return ISOTP_OK;
}

isotp_status_t isotp_send_functional(isotp_link_t *link, const uint8_t *data, uint32_t len, uint32_t now_ms)
{
    (void)now_ms;
    if (link == NULL || data == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (!link->cfg.func_tx) {
        return ISOTP_ERR_INVALID_CONFIG;
    }
    if (len == 0U || len > sf_capacity(link->cfg.tx_dl, addr_len(&link->cfg))) {
        return ISOTP_ERR_INVALID_LENGTH; /* functional messages are single frames only */
    }
    if (isotp_tx_busy(link)) {
        return ISOTP_ERR_BUSY;
    }
    link->tx_func  = true;
    link->tx_data  = data;
    link->tx_len   = len;
    link->tx_off   = 0U;
    link->tx_state = ISOTP_TX_SEND_SF;
    return ISOTP_OK;
}

static void tx_abort(isotp_link_t *l)
{
    l->tx_state = ISOTP_TX_IDLE;
}

static void rx_abort(isotp_link_t *l)
{
    l->rx_state   = ISOTP_RX_IDLE;
    l->fc_pending = false; /* never send flow control for a reception that no longer exists */
}

/* The protocol part of isotp_poll(): timers, then at most one frame. */
static isotp_status_t poll_protocol(isotp_link_t *link, uint32_t now_ms, can_frame_t *out, bool *have_frame)
{
    /* timers (one error per call; a second simultaneous timeout shows up on the next call). A timer
     * whose frame is still waiting for its transmit confirmation has not really started yet. */
    if (link->tx_state == ISOTP_TX_WAIT_FC && link->in_flight != IN_FLIGHT_DATA &&
        time_reached(now_ms, link->tx_deadline)) {
        tx_abort(link);
        return ISOTP_ERR_TIMEOUT_BS;
    }
    if (link->rx_state == ISOTP_RX_RECEIVING && !link->fc_pending && link->in_flight != IN_FLIGHT_FC &&
        time_reached(now_ms, link->rx_deadline)) {
        rx_abort(link);
        return ISOTP_ERR_TIMEOUT_CR;
    }
    if (link->in_flight != IN_FLIGHT_NONE) {
        return ISOTP_OK; /* one frame at a time: wait for the confirmation of the last one */
    }

    /* a flow control frame we owe the peer goes first */
    if (link->fc_pending) {
        const uint8_t hdr[3] = {(uint8_t)((PCI_FC << 4) | link->fc_status), link->cfg.block_size,
                                link->cfg.stmin};
        make_frame(link, out, hdr, 3U, NULL, 0U);
        link->fc_pending = false;
        if (link->rx_state == ISOTP_RX_RECEIVING) {
            link->rx_deadline = now_ms + link->cfg.n_cr_ms; /* now wait for the CF */
        }
        *have_frame = true;
        return ISOTP_OK;
    }

    switch (link->tx_state) {
    case ISOTP_TX_SEND_SF: {
        /* up to 7 bytes (6 with an address byte): one header byte holds the length;
         * longer (CAN FD only): 0x00, length */
        const bool    short_sf = link->tx_len <= sf_capacity(ISOTP_DL_CLASSIC, addr_len(&link->cfg));
        const uint8_t hdr[2]   = {short_sf ? (uint8_t)((PCI_SF << 4) | link->tx_len) : (uint8_t)(PCI_SF << 4),
                                  (uint8_t)link->tx_len};
        const uint8_t hdr_len  = short_sf ? 1U : 2U;
        make_frame(link, out, hdr, hdr_len, link->tx_data, (uint8_t)link->tx_len);
        link->tx_state = ISOTP_TX_IDLE;
        *have_frame    = true;
        break;
    }
    case ISOTP_TX_SEND_FF: {
        /* up to 4095 bytes: 12-bit length in the first two bytes. Longer: escape, the 12-bit field
         * is 0 and the length follows as a 32-bit big-endian number in bytes 2..5. */
        const uint32_t n       = link->tx_len;
        const bool     escape  = n > ISOTP_FF_DL_12BIT_MAX;
        const uint8_t  hdr[6]  = {(uint8_t)((PCI_FF << 4) | (escape ? 0U : (n >> 8))),
                                  escape ? 0U : (uint8_t)(n & 0xFFU),
                                  (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
        const uint8_t  hdr_len = escape ? 6U : 2U;
        const uint8_t  ff_data = (uint8_t)(link->cfg.tx_dl - addr_len(&link->cfg) - hdr_len);
        make_frame(link, out, hdr, hdr_len, link->tx_data, ff_data);
        link->tx_off      = ff_data;
        link->tx_sn       = 1U;
        link->tx_wft      = 0U;
        link->tx_state    = ISOTP_TX_WAIT_FC;
        link->tx_deadline = now_ms + link->cfg.n_bs_ms;
        *have_frame       = true;
        break;
    }
    case ISOTP_TX_SEND_CF: {
        const bool cf_due = link->us_clock ? (link->now_us >= link->tx_next_cf_us)
                                           : time_reached(now_ms, link->tx_next_cf);
        if (!cf_due) {
            break; /* honour the receiver's STmin */
        }
        const uint32_t remaining = link->tx_len - link->tx_off;
        const uint8_t  cf_data   = cf_capacity(link->cfg.tx_dl, addr_len(&link->cfg));
        const uint8_t  n         = (remaining > cf_data) ? cf_data : (uint8_t)remaining;
        const uint8_t  hdr[1]    = {(uint8_t)((PCI_CF << 4) | (link->tx_sn & 0xFU))};
        make_frame(link, out, hdr, 1U, &link->tx_data[link->tx_off], n);
        link->tx_off = link->tx_off + n;
        link->tx_sn  = (uint8_t)((link->tx_sn + 1U) & 0xFU);
        *have_frame  = true;
        if (link->tx_off >= link->tx_len) {
            link->tx_state = ISOTP_TX_IDLE; /* message fully sent */
        } else if (link->tx_bs > 0U && --link->tx_bs_left == 0U) {
            link->tx_state    = ISOTP_TX_WAIT_FC; /* end of block: wait for the next FC */
            link->tx_deadline = now_ms + link->cfg.n_bs_ms;
        } else {
            link->tx_next_cf    = now_ms + link->tx_stmin_ms;
            link->tx_next_cf_us = link->now_us + link->tx_stmin_us;
        }
        break;
    }
    case ISOTP_TX_IDLE:
    case ISOTP_TX_WAIT_FC:
    default:
        break;
    }
    return ISOTP_OK;
}

static isotp_status_t poll_impl(isotp_link_t *link, uint32_t now_ms, can_frame_t *out, bool *have_frame)
{
    if (link == NULL || out == NULL || have_frame == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    *have_frame = false;
    if (link->in_flight != IN_FLIGHT_NONE && time_reached(now_ms, link->confirm_deadline)) {
        const bool fc   = link->in_flight == IN_FLIGHT_FC;
        link->in_flight = IN_FLIGHT_NONE;
        if (fc) {
            rx_abort(link); /* the peer never got our flow control */
            return ISOTP_ERR_TIMEOUT_AR;
        }
        tx_abort(link);
        return ISOTP_ERR_TIMEOUT_AS;
    }
    const isotp_status_t st = poll_protocol(link, now_ms, out, have_frame);
    if (*have_frame && link->cfg.tx_confirm) {
        const bool fc          = (out->data[addr_len(&link->cfg)] >> 4) == PCI_FC;
        link->in_flight        = fc ? IN_FLIGHT_FC : IN_FLIGHT_DATA;
        link->confirm_deadline = now_ms + (fc ? link->cfg.n_ar_ms : link->cfg.n_as_ms);
    }
    return st;
}

static isotp_status_t confirm_impl(isotp_link_t *link, uint32_t now_ms)
{
    if (link == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (link->in_flight == IN_FLIGHT_NONE) {
        return ISOTP_ERR_NOT_PENDING; /* nothing sent, already confirmed, or confirmed too late */
    }
    /* the frame is really on the bus now: the timers that follow it start here */
    if (link->in_flight == IN_FLIGHT_FC) {
        if (link->rx_state == ISOTP_RX_RECEIVING) {
            link->rx_deadline = now_ms + link->cfg.n_cr_ms;
        }
    } else if (link->tx_state == ISOTP_TX_WAIT_FC) {
        link->tx_deadline = now_ms + link->cfg.n_bs_ms;
    } else if (link->tx_state == ISOTP_TX_SEND_CF) {
        link->tx_next_cf    = now_ms + link->tx_stmin_ms;
        link->tx_next_cf_us = link->now_us + link->tx_stmin_us;
    } else {
        /* SF or last CF: the message is complete */
    }
    link->in_flight = IN_FLIGHT_NONE;
    return ISOTP_OK;
}

/* ---- receiving --------------------------------------------------------- */

/* The handlers below see the frame through a view without the address byte (if any):
 *   d  = the ISO-TP bytes (d[0] is the protocol control byte)
 *   n  = how many there are (frame length minus the address byte, always >= 1)
 *   dl = the whole frame's length, which decides classic vs CAN FD rules */

/* Check a single frame's header; on success *len and *off give the payload. */
static isotp_status_t parse_single_frame(const uint8_t *d, uint8_t n, uint8_t dl, uint8_t *len_out,
                                         uint8_t *off_out)
{
    const uint8_t nibble = d[0] & 0x0FU;
    uint8_t       len;
    uint8_t       off;
    if (nibble != 0U) { /* classic header: the length is in the low nibble, frame is at most 8 bytes */
        len = nibble;
        off = 1U;
        if (dl > CAN_MAX_DLC || n < (uint8_t)(1U + len)) { /* also caps len at 7 (6 with an address) */
            return ISOTP_ERR_INVALID_FRAME;
        }
    } else { /* escape header (CAN FD): 0x00, then the length in the second byte */
        len = d[1];
        off = 2U;
        if (dl <= CAN_MAX_DLC || len == 0U || len > (uint8_t)(n - 2U)) {
            return ISOTP_ERR_INVALID_FRAME;
        }
    }
    *len_out = len;
    *off_out = off;
    return ISOTP_OK;
}

static isotp_status_t rx_single_frame(isotp_link_t *l, const uint8_t *d, uint8_t n, uint8_t dl)
{
    uint8_t              len = 0U;
    uint8_t              off = 0U;
    const isotp_status_t st  = parse_single_frame(d, n, dl, &len, &off);
    if (st != ISOTP_OK) {
        return st;
    }
    if (l->rx_state == ISOTP_RX_COMPLETE) {
        return ISOTP_ERR_RX_OVERRUN; /* consumer has not read the last message */
    }
    const bool replaced = (l->rx_state == ISOTP_RX_RECEIVING);
    rx_abort(l); /* a SF in the middle of a multi-frame reception replaces it */
    if (len > l->rx_cap) {
        return ISOTP_ERR_RX_OVERFLOW;
    }
    memcpy(l->rx_buf, &d[off], len);
    l->rx_len   = len;
    l->rx_off   = len; /* keep rx_off <= rx_len: it may still hold a longer, earlier message's count */
    l->rx_state = ISOTP_RX_COMPLETE;
    return replaced ? ISOTP_ERR_UNEXP_PDU : ISOTP_OK; /* the new message is stored either way */
}

static isotp_status_t rx_first_frame(isotp_link_t *l, const uint8_t *d, uint8_t n, uint8_t dl,
                                     uint32_t now_ms)
{
    /* An FF always fills the sender's frame, and that size is what the sender will use for every CF.
     * dl >= 8 also guarantees n >= 7, so the escape's bytes d[2..5] exist. */
    if (dl < CAN_MAX_DLC) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    uint32_t len = ((uint32_t)(d[0] & 0x0FU) << 8) | d[1];
    uint8_t  hdr = 2U;
    if (len == 0U) { /* escape: 32-bit big-endian length in bytes 2..5 */
        len = ((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
        hdr = 6U;
        if (len <= ISOTP_FF_DL_12BIT_MAX) {
            return ISOTP_ERR_INVALID_FRAME; /* the escape is only for lengths the 12-bit field cannot hold */
        }
    } else if (len <= sf_capacity(dl, addr_len(&l->cfg))) {
        return ISOTP_ERR_INVALID_FRAME; /* would have fitted a single frame of this size */
    }
    if (l->rx_state == ISOTP_RX_COMPLETE) {
        return ISOTP_ERR_RX_OVERRUN;
    }
    const bool replaced = (l->rx_state == ISOTP_RX_RECEIVING);
    rx_abort(l); /* an FF in the middle of a reception restarts it */
    if (len > l->rx_cap) {
        l->fc_pending = true;
        l->fc_status  = (uint8_t)FS_OVERFLOW;
        return ISOTP_ERR_RX_OVERFLOW;
    }
    l->rx_dl = dl;
    const uint8_t ff_data = (uint8_t)(n - hdr);
    memcpy(l->rx_buf, &d[hdr], ff_data);
    l->rx_len      = len;
    l->rx_off      = ff_data;
    l->rx_sn       = 1U;
    l->rx_block    = 0U;
    l->rx_state    = ISOTP_RX_RECEIVING;
    l->rx_deadline = now_ms + l->cfg.n_cr_ms;
    l->fc_pending  = true;
    l->fc_status   = (uint8_t)FS_CTS;
    return replaced ? ISOTP_ERR_UNEXP_PDU : ISOTP_OK; /* the new message is started either way */
}

static isotp_status_t rx_consecutive_frame(isotp_link_t *l, const uint8_t *d, uint8_t n, uint8_t dl,
                                           uint32_t now_ms)
{
    if (l->rx_state != ISOTP_RX_RECEIVING) {
        return ISOTP_OK; /* stray CF: ignored */
    }
    if ((d[0] & 0x0FU) != l->rx_sn) {
        rx_abort(l);
        return ISOTP_ERR_WRONG_SN;
    }
    const uint32_t remaining = l->rx_len - l->rx_off;
    const uint8_t  cf_data   = cf_capacity(l->rx_dl, addr_len(&l->cfg));
    const uint8_t  take      = (remaining > cf_data) ? cf_data : (uint8_t)remaining;
    /* every CF but the last is as long as the FF was; the last one only has to hold its data */
    if (n < (uint8_t)(1U + take) || (take == cf_data && dl != l->rx_dl) ||
        (uint32_t)l->rx_off + take > l->rx_cap) {
        rx_abort(l);
        return ISOTP_ERR_INVALID_FRAME;
    }
    memcpy(&l->rx_buf[l->rx_off], &d[1], take);
    l->rx_off = l->rx_off + take;
    if (l->rx_off >= l->rx_len) {
        l->rx_state = ISOTP_RX_COMPLETE;
        return ISOTP_OK;
    }
    l->rx_sn       = (uint8_t)((l->rx_sn + 1U) & 0xFU);
    l->rx_deadline = now_ms + l->cfg.n_cr_ms;
    l->rx_block    = (uint8_t)(l->rx_block + 1U);
    if (l->cfg.block_size > 0U && l->rx_block >= l->cfg.block_size) {
        l->rx_block   = 0U;
        l->fc_pending = true;
        l->fc_status  = (uint8_t)FS_CTS;
    }
    return ISOTP_OK;
}

static isotp_status_t tx_flow_control(isotp_link_t *l, const uint8_t *d, uint8_t n, uint32_t now_ms)
{
    if (l->tx_state != ISOTP_TX_WAIT_FC) {
        return ISOTP_OK; /* unexpected FC: ignored */
    }
    if (n < 3U) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    switch (d[0] & 0x0FU) {
    case FS_CTS:
        l->tx_bs        = d[1];
        l->tx_bs_left   = d[1];
        l->tx_stmin_ms  = stmin_to_ms(d[2]);
        l->tx_wft       = 0U;
        l->tx_stmin_us  = stmin_to_us(d[2]);
        l->tx_next_cf   = now_ms; /* first CF of a block may go out at once */
        l->tx_next_cf_us = l->now_us;
        l->tx_state     = ISOTP_TX_SEND_CF;
        return ISOTP_OK;
    case FS_WAIT:
        if (l->tx_wft >= l->cfg.wft_max) { /* compare before counting: no 8-bit wrap to reason about */
            tx_abort(l);
            return ISOTP_ERR_WFT_EXCEEDED;
        }
        l->tx_wft = (uint8_t)(l->tx_wft + 1U);
        l->tx_deadline = now_ms + l->cfg.n_bs_ms; /* keep waiting, restart N_Bs */
        return ISOTP_OK;
    case FS_OVERFLOW:
        tx_abort(l);
        return ISOTP_ERR_PEER_OVERFLOW;
    default:
        tx_abort(l);
        return ISOTP_ERR_INVALID_FS;
    }
}

/* A frame on the functional id: only single frames exist there, and they have their own buffer. */
static isotp_status_t rx_functional(isotp_link_t *l, const can_frame_t *f)
{
    const uint8_t a = addr_len(&l->cfg);
    if (l->cfg.addressing == ISOTP_ADDR_MIXED && (f->dlc == 0U || f->data[0] != l->cfg.rx_addr)) {
        return ISOTP_OK; /* mixed: the extension byte must match too (extended was checked by the caller) */
    }
    if (f->dlc <= a) {
        return ISOTP_ERR_INVALID_FRAME; /* no PCI byte */
    }
    const uint8_t *d = &f->data[a];
    const uint8_t  n = (uint8_t)(f->dlc - a);
    if ((d[0] >> 4) != PCI_SF) {
        return ISOTP_OK; /* multi-frame functional messages do not exist: ignored */
    }
    uint8_t              len = 0U;
    uint8_t              off = 0U;
    const isotp_status_t st  = parse_single_frame(d, n, f->dlc, &len, &off);
    if (st != ISOTP_OK) {
        return st;
    }
    if (l->func_ready) {
        return ISOTP_ERR_RX_OVERRUN; /* the previous functional message was not read */
    }
    memcpy(l->func_buf, &d[off], len); /* len <= 62 = sizeof func_buf (64-byte frame, 2-byte header) */
    l->func_len   = len;
    l->func_ready = true;
    return ISOTP_OK;
}

static isotp_status_t on_frame_impl(isotp_link_t *link, const can_frame_t *frame, uint32_t now_ms)
{
    if (link == NULL || frame == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (can_frame_validate(frame) != CAN_OK) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    if (frame->extended != link->cfg.extended) {
        return ISOTP_OK; /* not addressed to this link */
    }
    if (link->cfg.func_rx && frame->id == link->cfg.func_rx_id) {
        /* NORMAL / MIXED: the id alone says functional. EXTENDED: byte 0 must be our functional address
         * (the id may be the physical one too; anything else falls through to the physical checks). */
        if (link->cfg.addressing != ISOTP_ADDR_EXTENDED ||
            (frame->dlc > 0U && frame->data[0] == link->cfg.func_rx_addr)) {
            return rx_functional(link, frame);
        }
    }
    if (frame->id != link->cfg.rx_id) {
        return ISOTP_OK; /* not addressed to this link */
    }
    const uint8_t a = addr_len(&link->cfg);
    if (a == 1U && (frame->dlc == 0U || frame->data[0] != link->cfg.rx_addr)) {
        return ISOTP_OK; /* same id, but no address byte or another node's: not for this link */
    }
    if (frame->dlc <= a) {
        return ISOTP_ERR_INVALID_FRAME; /* no PCI byte */
    }
    const uint8_t *d   = &frame->data[a];
    const uint8_t  n   = (uint8_t)(frame->dlc - a);
    const uint8_t  pci = (uint8_t)(d[0] >> 4);
    if (link->rx_state == ISOTP_RX_RECEIVING && pci != PCI_FC && frame->fd != link->rx_fd) {
        return ISOTP_OK; /* other format: neither ends the message being received nor joins it */
    }
    switch (pci) {
    case PCI_SF: return rx_single_frame(link, d, n, frame->dlc);
    case PCI_FF: {
        const isotp_status_t st = rx_first_frame(link, d, n, frame->dlc, now_ms);
        link->rx_fd             = frame->fd;
        return st;
    }
    case PCI_CF: return rx_consecutive_frame(link, d, n, frame->dlc, now_ms);
    case PCI_FC: return tx_flow_control(link, d, n, now_ms);
    default:     return ISOTP_ERR_INVALID_FRAME;
    }
}

isotp_status_t isotp_receive(isotp_link_t *link, uint8_t *out, uint32_t out_cap, uint32_t *len)
{
    if (link == NULL || out == NULL || len == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (link->rx_state != ISOTP_RX_COMPLETE) {
        return ISOTP_ERR_NO_MESSAGE;
    }
    if (out_cap < link->rx_len) {
        return ISOTP_ERR_INVALID_LENGTH; /* message stays queued */
    }
    memcpy(out, link->rx_buf, link->rx_len);
    *len           = link->rx_len;
    link->rx_state = ISOTP_RX_IDLE;
    return ISOTP_OK;
}

isotp_status_t isotp_receive_functional(isotp_link_t *link, uint8_t *out, uint32_t out_cap, uint32_t *len)
{
    if (link == NULL || out == NULL || len == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (!link->func_ready) {
        return ISOTP_ERR_NO_MESSAGE;
    }
    if (out_cap < link->func_len) {
        return ISOTP_ERR_INVALID_LENGTH; /* message stays queued */
    }
    memcpy(out, link->func_buf, link->func_len);
    *len             = link->func_len;
    link->func_ready = false;
    return ISOTP_OK;
}

/* ---- clocks ------------------------------------------------------------- */
/* Every entry point sets the link's clock, then runs the same code. The ms functions behave as before
 * (STmin of 100..900 us is rounded up to 1 ms); the _us functions time STmin in microseconds and derive
 * the millisecond timers (N_Bs, N_Cr, N_As, N_Ar) from the same clock. */

#define SET_CLOCK_MS(l, t)  ((l)->us_clock = false, (l)->now_us = (uint64_t)(t) * 1000U)
#define SET_CLOCK_US(l, t)  ((l)->us_clock = true, (l)->now_us = (t))

isotp_status_t isotp_poll(isotp_link_t *link, uint32_t now_ms, can_frame_t *out, bool *have_frame)
{
    if (link != NULL) {
        SET_CLOCK_MS(link, now_ms);
    }
    return poll_impl(link, now_ms, out, have_frame);
}

isotp_status_t isotp_poll_us(isotp_link_t *link, uint64_t now_us, can_frame_t *out, bool *have_frame)
{
    if (link != NULL) {
        SET_CLOCK_US(link, now_us);
    }
    return poll_impl(link, (uint32_t)(now_us / 1000U), out, have_frame);
}

isotp_status_t isotp_on_frame(isotp_link_t *link, const can_frame_t *frame, uint32_t now_ms)
{
    if (link != NULL) {
        SET_CLOCK_MS(link, now_ms);
    }
    return on_frame_impl(link, frame, now_ms);
}

isotp_status_t isotp_on_frame_us(isotp_link_t *link, const can_frame_t *frame, uint64_t now_us)
{
    if (link != NULL) {
        SET_CLOCK_US(link, now_us);
    }
    return on_frame_impl(link, frame, (uint32_t)(now_us / 1000U));
}

isotp_status_t isotp_tx_confirm(isotp_link_t *link, uint32_t now_ms)
{
    if (link != NULL) {
        SET_CLOCK_MS(link, now_ms);
    }
    return confirm_impl(link, now_ms);
}

isotp_status_t isotp_tx_confirm_us(isotp_link_t *link, uint64_t now_us)
{
    if (link != NULL) {
        SET_CLOCK_US(link, now_us);
    }
    return confirm_impl(link, (uint32_t)(now_us / 1000U));
}
