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

/* Payload capacity of one frame whose data length (CAN_DL) is dl bytes. With dl == 8 these are the
 * classic numbers (SF 7, FF 6, CF 7); larger CAN FD frames use a 2-byte header for the SF and FF. */
static uint8_t sf_capacity(uint8_t dl)
{
    return (dl <= CAN_MAX_DLC) ? (uint8_t)ISOTP_SF_MAX_DATA : (uint8_t)(dl - 2U);
}

static uint8_t cf_capacity(uint8_t dl)
{
    return (uint8_t)(dl - 1U);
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

/* Build a frame of hdr_len + n bytes. The caller guarantees hdr_len + n <= cfg.tx_dl.
 * Classic link (tx_dl == 8): padded to 8 bytes if pad_enabled, otherwise exactly hdr_len + n.
 * CAN FD link: rounded up to the next legal CAN FD length (frames of up to 8 bytes keep their
 * length unless pad_enabled asks for 8); the padding bytes are cfg.pad_byte. */
static void make_frame(const isotp_link_t *l, can_frame_t *f, const uint8_t *hdr, uint8_t hdr_len,
                       const uint8_t *payload, uint8_t n)
{
    const uint8_t total = (uint8_t)(hdr_len + n);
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
    f->id       = l->cfg.tx_id;
    f->extended = l->cfg.extended;
    f->fd       = l->cfg.tx_dl > CAN_MAX_DLC;
    f->dlc      = dlc;
    memset(f->data, l->cfg.pad_byte, dlc);
    memcpy(f->data, hdr, hdr_len);
    if (n > 0U) {
        memcpy(&f->data[hdr_len], payload, n);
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
    if (cfg->tx_id > max_id || cfg->rx_id > max_id || cfg->tx_id == cfg->rx_id ||
        !stmin_valid(cfg->stmin) || cfg->n_bs_ms == 0U || cfg->n_bs_ms > 0x7FFFFFFFU ||
        cfg->n_cr_ms == 0U || cfg->n_cr_ms > 0x7FFFFFFFU || rx_cap == 0U ||
        !tx_dl_valid(cfg->tx_dl)) {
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
    return link != NULL && link->tx_state != ISOTP_TX_IDLE;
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
    if (link->tx_state != ISOTP_TX_IDLE) {
        return ISOTP_ERR_BUSY;
    }
    link->tx_data  = data;
    link->tx_len   = len;
    link->tx_off   = 0U;
    link->tx_sn    = 0U;
    link->tx_wft   = 0U;
    link->tx_state = (len <= sf_capacity(link->cfg.tx_dl)) ? ISOTP_TX_SEND_SF : ISOTP_TX_SEND_FF;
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

isotp_status_t isotp_poll(isotp_link_t *link, uint32_t now_ms, can_frame_t *out, bool *have_frame)
{
    if (link == NULL || out == NULL || have_frame == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    *have_frame = false;

    /* timers (one error per call; a second simultaneous timeout shows up on the next call) */
    if (link->tx_state == ISOTP_TX_WAIT_FC && time_reached(now_ms, link->tx_deadline)) {
        tx_abort(link);
        return ISOTP_ERR_TIMEOUT_BS;
    }
    if (link->rx_state == ISOTP_RX_RECEIVING && !link->fc_pending &&
        time_reached(now_ms, link->rx_deadline)) {
        rx_abort(link);
        return ISOTP_ERR_TIMEOUT_CR;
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
        /* up to 7 bytes: one header byte holds the length; longer (CAN FD only): 0x00, length */
        const uint8_t hdr[2] = {(link->tx_len <= ISOTP_SF_MAX_DATA)
                                    ? (uint8_t)((PCI_SF << 4) | link->tx_len)
                                    : (uint8_t)(PCI_SF << 4),
                                (uint8_t)link->tx_len};
        const uint8_t hdr_len = (link->tx_len <= ISOTP_SF_MAX_DATA) ? 1U : 2U;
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
        const uint8_t  ff_data = (uint8_t)(link->cfg.tx_dl - hdr_len);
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
        if (!time_reached(now_ms, link->tx_next_cf)) {
            break; /* honour the receiver's STmin */
        }
        const uint32_t remaining = link->tx_len - link->tx_off;
        const uint8_t  cf_data   = cf_capacity(link->cfg.tx_dl);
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
            link->tx_next_cf = now_ms + link->tx_stmin_ms;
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

/* ---- receiving --------------------------------------------------------- */

static isotp_status_t rx_single_frame(isotp_link_t *l, const can_frame_t *f)
{
    const uint8_t nibble = f->data[0] & 0x0FU;
    uint8_t       len;
    uint8_t       off;
    if (nibble != 0U) { /* classic header: the length is in the low nibble, frame is at most 8 bytes */
        len = nibble;
        off = 1U;
        if (len > ISOTP_SF_MAX_DATA || f->dlc > CAN_MAX_DLC || f->dlc < (uint8_t)(1U + len)) {
            return ISOTP_ERR_INVALID_FRAME;
        }
    } else { /* escape header (CAN FD): 0x00, then the length in the second byte */
        len = f->data[1];
        off = 2U;
        if (f->dlc <= CAN_MAX_DLC || len == 0U || len > (uint8_t)(f->dlc - 2U)) {
            return ISOTP_ERR_INVALID_FRAME;
        }
    }
    if (l->rx_state == ISOTP_RX_COMPLETE) {
        return ISOTP_ERR_RX_OVERRUN; /* consumer has not read the last message */
    }
    rx_abort(l); /* a SF in the middle of a multi-frame reception replaces it */
    if (len > l->rx_cap) {
        return ISOTP_ERR_RX_OVERFLOW;
    }
    memcpy(l->rx_buf, &f->data[off], len);
    l->rx_len   = len;
    l->rx_off   = len; /* keep rx_off <= rx_len: it may still hold a longer, earlier message's count */
    l->rx_state = ISOTP_RX_COMPLETE;
    return ISOTP_OK;
}

static isotp_status_t rx_first_frame(isotp_link_t *l, const can_frame_t *f, uint32_t now_ms)
{
    /* An FF always fills the sender's frame, and that size is what the sender will use for every CF. */
    if (f->dlc < CAN_MAX_DLC) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    uint32_t      len = ((uint32_t)(f->data[0] & 0x0FU) << 8) | f->data[1];
    uint8_t       hdr = 2U;
    if (len == 0U) { /* escape: 32-bit big-endian length in bytes 2..5 */
        len = ((uint32_t)f->data[2] << 24) | ((uint32_t)f->data[3] << 16) | ((uint32_t)f->data[4] << 8) |
              f->data[5];
        hdr = 6U;
        if (len <= ISOTP_FF_DL_12BIT_MAX) {
            return ISOTP_ERR_INVALID_FRAME; /* the escape is only for lengths the 12-bit field cannot hold */
        }
    } else if (len <= sf_capacity(f->dlc)) {
        return ISOTP_ERR_INVALID_FRAME; /* would have fitted a single frame of this size */
    }
    if (l->rx_state == ISOTP_RX_COMPLETE) {
        return ISOTP_ERR_RX_OVERRUN;
    }
    rx_abort(l); /* an FF in the middle of a reception restarts it */
    if (len > l->rx_cap) {
        l->fc_pending = true;
        l->fc_status  = (uint8_t)FS_OVERFLOW;
        return ISOTP_ERR_RX_OVERFLOW;
    }
    l->rx_dl = f->dlc;
    const uint8_t ff_data = (uint8_t)(f->dlc - hdr);
    memcpy(l->rx_buf, &f->data[hdr], ff_data);
    l->rx_len      = len;
    l->rx_off      = ff_data;
    l->rx_sn       = 1U;
    l->rx_block    = 0U;
    l->rx_state    = ISOTP_RX_RECEIVING;
    l->rx_deadline = now_ms + l->cfg.n_cr_ms;
    l->fc_pending  = true;
    l->fc_status   = (uint8_t)FS_CTS;
    return ISOTP_OK;
}

static isotp_status_t rx_consecutive_frame(isotp_link_t *l, const can_frame_t *f, uint32_t now_ms)
{
    if (l->rx_state != ISOTP_RX_RECEIVING) {
        return ISOTP_OK; /* stray CF: ignored */
    }
    if ((f->data[0] & 0x0FU) != l->rx_sn) {
        rx_abort(l);
        return ISOTP_ERR_WRONG_SN;
    }
    const uint32_t remaining = l->rx_len - l->rx_off;
    const uint8_t  cf_data   = cf_capacity(l->rx_dl);
    const uint8_t  n         = (remaining > cf_data) ? cf_data : (uint8_t)remaining;
    /* every CF but the last is as long as the FF was; the last one only has to hold its data */
    if (f->dlc < (uint8_t)(1U + n) || (n == cf_data && f->dlc != l->rx_dl) ||
        (uint32_t)l->rx_off + n > l->rx_cap) {
        rx_abort(l);
        return ISOTP_ERR_INVALID_FRAME;
    }
    memcpy(&l->rx_buf[l->rx_off], &f->data[1], n);
    l->rx_off = l->rx_off + n;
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

static isotp_status_t tx_flow_control(isotp_link_t *l, const can_frame_t *f, uint32_t now_ms)
{
    if (l->tx_state != ISOTP_TX_WAIT_FC) {
        return ISOTP_OK; /* unexpected FC: ignored */
    }
    if (f->dlc < 3U) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    switch (f->data[0] & 0x0FU) {
    case FS_CTS:
        l->tx_bs        = f->data[1];
        l->tx_bs_left   = f->data[1];
        l->tx_stmin_ms  = stmin_to_ms(f->data[2]);
        l->tx_wft       = 0U;
        l->tx_next_cf   = now_ms; /* first CF of a block may go out at once */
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

isotp_status_t isotp_on_frame(isotp_link_t *link, const can_frame_t *frame, uint32_t now_ms)
{
    if (link == NULL || frame == NULL) {
        return ISOTP_ERR_NULL_ARG;
    }
    if (can_frame_validate(frame) != CAN_OK) {
        return ISOTP_ERR_INVALID_FRAME;
    }
    if (frame->id != link->cfg.rx_id || frame->extended != link->cfg.extended) {
        return ISOTP_OK; /* not addressed to this link */
    }
    if (frame->dlc == 0U) {
        return ISOTP_ERR_INVALID_FRAME; /* no PCI byte */
    }
    switch ((uint8_t)(frame->data[0] >> 4)) {
    case PCI_SF: return rx_single_frame(link, frame);
    case PCI_FF: return rx_first_frame(link, frame, now_ms);
    case PCI_CF: return rx_consecutive_frame(link, frame, now_ms);
    case PCI_FC: return tx_flow_control(link, frame, now_ms);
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
