/*
 * libFuzzer target for the ISO-TP link and the UDS ECU. The input is a small header
 * (link configuration) followed by a stream of operations: feed a received frame,
 * poll for a frame to transmit, start a send, read a received message, run the UDS
 * ECU, and move the clock. Frames are fully random: bad PCI, short dlc, wrong ids,
 * out-of-range lengths and flow-control values all occur.
 *
 * Invariants checked after every operation (abort() on violation):
 *   - the link's private state is internally consistent (offsets inside lengths and buffers);
 *   - isotp_tx_busy()/isotp_rx_ready() agree with the state fields;
 *   - every frame the link transmits is well formed: id, a legal length for its kind (classic
 *     1..8, CAN FD up to the configured frame size), the FD flag matching the configuration,
 *     a valid PCI header whose length fields fit the frame, padding rules followed;
 *   - isotp_receive() on success returns at most `cap` bytes and frees the buffer, and on
 *     failure leaves the message waiting;
 *   - a successful isotp_send() makes the link busy, and a send while busy returns BUSY;
 *   - the UDS ECU's reply always starts with 0x62 or 0x7F.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libcan/uds.h"

#define FUZZ_MAX 8192U /* messages up to this length; above 4095 the first frame uses the 32-bit escape */
#define UDS_MAX 4095U  /* the simulated UDS server caps a reply at 4095 bytes */

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "CHECK failed: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

typedef struct {
    const uint8_t *p;
    size_t         left;
} reader_t;

static uint8_t rd8(reader_t *r)
{
    if (r->left == 0U) {
        return 0;
    }
    r->left--;
    return *r->p++;
}

static uint16_t rd16(reader_t *r)
{
    const uint16_t hi = rd8(r);
    return (uint16_t)((hi << 8) | rd8(r));
}

static uint8_t       sendbuf[FUZZ_MAX];
static uint8_t       rxbuf[FUZZ_MAX];
static uint8_t       outbuf[FUZZ_MAX + 1U];
static uint8_t       ecu_req[FUZZ_MAX], ecu_resp[UDS_MAX];
static const uint8_t did_a[17] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17};
static const uint8_t did_b[1]  = {0x55};
static const uds_did_t dids[2] = {{.did = 0xF190U, .data = did_a, .len = sizeof did_a}, {.did = 0xF186U, .data = did_b, .len = sizeof did_b}};

static void check_state(const isotp_link_t *l)
{
    CHECK((unsigned)l->tx_state <= (unsigned)ISOTP_TX_SEND_CF);
    CHECK((unsigned)l->rx_state <= (unsigned)ISOTP_RX_COMPLETE);
    CHECK(l->func_len <= ISOTP_FUNC_MAX);
    CHECK(l->in_flight <= 2U && (l->cfg.tx_confirm || l->in_flight == 0U));
    CHECK(isotp_tx_busy(l) == (l->tx_state != ISOTP_TX_IDLE || l->in_flight == 1U));
    CHECK(isotp_rx_ready(l) == (l->rx_state == ISOTP_RX_COMPLETE));
    CHECK(l->rx_cap >= 1U && l->rx_cap <= FUZZ_MAX);
    CHECK(l->rx_len <= l->rx_cap);
    CHECK(l->rx_off <= l->rx_len);
    if (l->tx_state != ISOTP_TX_IDLE) {
        CHECK(l->tx_len >= 1U && l->tx_len <= FUZZ_MAX);
        CHECK(l->tx_off <= l->tx_len);
    }
    CHECK(l->tx_sn <= 15U && l->rx_sn <= 15U);
    if (l->rx_state == ISOTP_RX_RECEIVING) {
        CHECK(l->rx_dl >= 8U && can_fd_length_valid(l->rx_dl));
    }
}

static const uint8_t legal_dl[8] = {8, 12, 16, 20, 24, 32, 48, 64};

/* a = address bytes in front of the ISO-TP header (1 with extended or mixed addressing) */
static unsigned sf_cap(unsigned dl, unsigned a)
{
    return dl == 8U ? 7U - a : dl - 2U - a;
}

static void check_tx_frame(const isotp_link_t *l, const can_frame_t *f)
{
    /* physical id, or the functional id for the single frame of a functional message */
    CHECK(f->id == l->cfg.tx_id || (l->cfg.func_tx && l->tx_func && f->id == l->cfg.func_tx_id));
    CHECK(f->extended == l->cfg.extended);
    const unsigned dl = l->cfg.tx_dl;
    CHECK(f->dlc >= 1U && f->dlc <= dl);
    CHECK(f->fd == (dl > 8U));
    CHECK(f->brs == (f->fd && l->cfg.brs)); /* bit-rate switch on every frame of a BRS link, never classic */
    CHECK(can_frame_validate(f) == CAN_OK);
    if (l->cfg.pad_enabled) {
        CHECK(dl == 8U ? f->dlc == 8U : f->dlc >= 8U);
    }
    const unsigned a = l->cfg.addressing == ISOTP_ADDR_NORMAL ? 0U : 1U;
    if (a == 1U) {
        /* every frame carries our address byte (extended: a functional message its functional address) */
        const bool func_ext = l->tx_func && l->cfg.addressing == ISOTP_ADDR_EXTENDED && f->id == l->cfg.func_tx_id &&
                              (f->data[1] >> 4) == 0U;
        CHECK(f->dlc >= 2U && f->data[0] == (func_ext ? l->cfg.func_tx_addr : l->cfg.tx_addr));
    }
    const uint8_t *d    = &f->data[a];
    const unsigned n_in = f->dlc - a; /* ISO-TP bytes after the address byte */
    const unsigned type = (unsigned)(d[0] >> 4);
    switch (type) {
    case 0: { /* single frame: classic header up to 7 (6) bytes, escape header (CAN FD only) above */
        const unsigned n = d[0] & 0xFU;
        if (n != 0U) {
            CHECK(n <= 7U - a && n_in >= 1U + n);
        } else {
            CHECK(dl > 8U && d[1] >= 8U - a && d[1] <= sf_cap(dl, a) && n_in >= 2U + d[1]);
        }
        break;
    }
    case 1: { /* first frame: fills the frame, and the message would not have fitted a single frame */
        unsigned n = (unsigned)(((d[0] & 0xFU) << 8) | d[1]);
        if (n == 0U) { /* 32-bit length escape: only for lengths above 4095 */
            n = ((unsigned)d[2] << 24) | ((unsigned)d[3] << 16) | ((unsigned)d[4] << 8) | d[5];
            CHECK(n > 4095U && n == l->tx_len);
        }
        CHECK(n > sf_cap(dl, a) && n <= FUZZ_MAX && f->dlc == dl);
        break;
    }
    case 2: /* consecutive frame: at least one data byte */
        CHECK(n_in >= 2U);
        break;
    case 3: /* flow control: status 0..2 */
        CHECK((d[0] & 0xFU) <= 2U && n_in >= 3U);
        break;
    default:
        abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    reader_t r = {data, size};

    isotp_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    const uint8_t flags = rd8(&r);
    cfg.extended        = (flags & 1U) != 0U;
    cfg.tx_dl           = legal_dl[(flags >> 2) & 7U];
    cfg.pad_enabled     = (flags & 2U) != 0U;
    cfg.brs             = (flags & 0x80U) != 0U; /* refused by isotp_init on a classic link */
    const unsigned mode = (flags >> 5) & 3U; /* 0 normal, 1 extended, 2 mixed, 3 normal */
    cfg.addressing      = mode == 1U ? ISOTP_ADDR_EXTENDED : mode == 2U ? ISOTP_ADDR_MIXED : ISOTP_ADDR_NORMAL;
    cfg.tx_addr         = mode == 1U ? 0xF1U : 0x99U;
    cfg.rx_addr         = mode == 1U ? 0x55U : 0x99U;
    cfg.tx_id           = cfg.extended ? 0x18DA00F1U : 0x7E8U;
    cfg.rx_id           = cfg.extended ? 0x18DAF100U : 0x7E0U;
    cfg.block_size      = rd8(&r);
    cfg.stmin           = rd8(&r);
    cfg.n_bs_ms         = 1U + rd8(&r); /* short timers so timeouts are reachable */
    cfg.n_cr_ms         = 1U + rd8(&r);
    const uint8_t wft   = rd8(&r);
    cfg.wft_max         = wft & 0x0FU;
    cfg.tx_confirm      = (wft & 0x10U) != 0U; /* transmit confirmation, with short N_As / N_Ar */
    cfg.n_as_ms         = 1U + ((wft >> 5) & 7U) * 10U;
    cfg.n_ar_ms         = 1U + ((wft >> 5) & 3U) * 20U;
    cfg.pad_byte        = rd8(&r);
    const uint16_t cap  = (uint16_t)(rd16(&r) % (FUZZ_MAX + 1U));
    const uint8_t  fsel = rd8(&r); /* functional addressing (refused with extended / mixed addressing) */
    cfg.func_tx         = (fsel & 1U) != 0U;
    cfg.func_rx         = (fsel & 2U) != 0U;
    cfg.func_tx_id      = cfg.extended ? 0x18DB00F1U : 0x7DFU;
    cfg.func_rx_id      = (fsel & 4U) != 0U ? cfg.rx_id : (cfg.extended ? 0x18DBF100U : 0x7DFU);
    cfg.func_tx_addr    = (fsel & 8U) != 0U ? 0xFFU : cfg.tx_addr; /* extended: sometimes our own byte */
    cfg.func_rx_addr    = (fsel & 16U) != 0U ? 0xFFU : cfg.rx_addr;

    isotp_link_t link;
    if (isotp_init(&link, &cfg, rxbuf, cap) != ISOTP_OK) {
        return 0; /* rejected configurations are fine: the point is that they are rejected */
    }
    uds_ecu_t ecu;
    CHECK(uds_ecu_init(&ecu, dids, 2, ecu_req, FUZZ_MAX, ecu_resp, UDS_MAX) ==
          UDS_OK);
    for (unsigned i = 0; i < sizeof sendbuf; i++) {
        sendbuf[i] = (uint8_t)(i * 13U + 7U);
    }
    check_state(&link);

    uint32_t now = rd8(&r) == 0U ? 0xFFFFFFF0U : 0U; /* sometimes start right before the wrap */
    const bool us_clock = (rd8(&r) & 1U) != 0U; /* half the runs use the microsecond functions */
    uint32_t   sub_us   = 0U;                    /* microseconds within the current millisecond */
    for (unsigned step = 0; step < 400U && r.left > 0U; step++) {
        const uint8_t op = rd8(&r) % 9U;
        switch (op) {
        case 0: { /* receive a frame */
            can_frame_t f;
            memset(&f, 0, sizeof f);
            const uint8_t sel = rd8(&r);
            f.id              = (sel & 1U) ? link.cfg.rx_id : (uint32_t)rd8(&r);
            const bool to_func = (sel & 0x20U) != 0U;
            if (to_func) {
                f.id = link.cfg.func_rx_id; /* the functional id (or garbage if not configured) */
            }
            f.extended        = ((sel & 2U) != 0U) ? !link.cfg.extended : link.cfg.extended;
            if ((sel & 4U) != 0U) {
                f.extended = link.cfg.extended; /* mostly the right format */
                f.id       = link.cfg.rx_id;
            }
            const uint8_t pick = rd8(&r);
            if ((pick & 0x80U) != 0U) { /* mostly legal lengths of either kind, FD flag set to suit */
                f.dlc = (uint8_t)(pick & 0x7FU) % 9U;
                if (f.dlc == 8U) {
                    f.dlc = legal_dl[rd8(&r) & 7U];
                }
                f.fd = f.dlc > 8U || (rd8(&r) & 1U) != 0U;
            } else { /* anything: illegal lengths, FD flag without FD length and the reverse */
                f.dlc = (uint8_t)(pick % 70U);
                f.fd  = (rd8(&r) & 1U) != 0U;
            }
            for (unsigned k = 0; k < CAN_FD_MAX_DLC; k++) {
                f.data[k] = rd8(&r);
            }
            f.brs = (sel & 0x10U) != 0U; /* also on classic frames, which makes them invalid */
            if (link.cfg.addressing != ISOTP_ADDR_NORMAL && (sel & 8U) == 0U) {
                /* mostly addressed to us (or functionally, in extended addressing) */
                f.data[0] = (to_func && link.cfg.addressing == ISOTP_ADDR_EXTENDED) ? link.cfg.func_rx_addr
                                                                                      : link.cfg.rx_addr;
            }
            const can_frame_t before = f;
            const bool           was_rx = (link.rx_state == ISOTP_RX_RECEIVING);
            const isotp_status_t rst    = us_clock ? isotp_on_frame_us(&link, &f, (uint64_t)now * 1000U + sub_us)
                                                           : isotp_on_frame(&link, &f, now);
            CHECK(memcmp(&f, &before, sizeof f) == 0); /* the frame is input only */
            if (rst == ISOTP_ERR_UNEXP_PDU) {
                /* only a new message can replace a reception, and the new one is then accepted */
                CHECK(was_rx && link.rx_state != ISOTP_RX_IDLE);
            }
            break;
        }
        case 1: { /* poll */
            can_frame_t f;
            memset(&f, 0, sizeof f);
            bool have = true;
            const uint8_t        busy_before = link.in_flight;
            const isotp_status_t st = us_clock ? isotp_poll_us(&link, (uint64_t)now * 1000U + sub_us, &f, &have)
                                                       : isotp_poll(&link, now, &f, &have);
            if (st == ISOTP_OK && have) {
                CHECK(busy_before == 0U); /* never a second frame while one is unconfirmed */
                check_tx_frame(&link, &f);
            } else {
                CHECK(!have);
            }
            break;
        }
        case 2: { /* start a send */
            const uint16_t len = rd16(&r) % (FUZZ_MAX + 1U); /* includes 0, and lengths above 4095 */
            const bool     was = isotp_tx_busy(&link);
            const isotp_status_t st = isotp_send(&link, sendbuf, len, now);
            if (len == 0U) {
                CHECK(st == ISOTP_ERR_INVALID_LENGTH); /* argument errors come before BUSY */
                CHECK(isotp_tx_busy(&link) == was);
            } else if (was) {
                CHECK(st == ISOTP_ERR_BUSY);
            } else {
                CHECK(st == ISOTP_OK && isotp_tx_busy(&link));
            }
            break;
        }
        case 3: { /* read a message */
            const uint16_t ocap = (uint16_t)(rd16(&r) % (FUZZ_MAX + 1U));
            uint32_t       len  = 0xBEEFU;
            const bool     had  = isotp_rx_ready(&link);
            const isotp_status_t st = isotp_receive(&link, outbuf, ocap, &len);
            if (st == ISOTP_OK) {
                CHECK(had && len >= 1U && len <= ocap && !isotp_rx_ready(&link));
            } else {
                CHECK(isotp_rx_ready(&link) == had); /* nothing consumed on failure */
                CHECK(len == 0xBEEFU);
            }
            break;
        }
        case 4: { /* UDS ECU */
            bool handled = false;
            const uds_status_t st = uds_ecu_service(&ecu, &link, now, &handled);
            if (handled) {
                CHECK(st == UDS_OK && isotp_tx_busy(&link));
                CHECK(ecu_resp[0] == 0x62U || ecu_resp[0] == 0x7FU);
            }
            break;
        }
        case 8: { /* functional: send one, or read one */
            if ((rd8(&r) & 1U) != 0U) {
                const uint8_t        len  = rd8(&r);
                const bool           was  = isotp_tx_busy(&link);
                const isotp_status_t st   = isotp_send_functional(&link, sendbuf, len, now);
                const unsigned       a    = link.cfg.addressing == ISOTP_ADDR_NORMAL ? 0U : 1U;
                const unsigned       smax = (link.cfg.tx_dl == 8U ? 7U : link.cfg.tx_dl - 2U) - a;
                if (!link.cfg.func_tx) {
                    CHECK(st == ISOTP_ERR_INVALID_CONFIG);
                } else if (len == 0U || len > smax) {
                    CHECK(st == ISOTP_ERR_INVALID_LENGTH);
                } else {
                    CHECK(st == (was ? ISOTP_ERR_BUSY : ISOTP_OK));
                }
            } else {
                const bool           was = isotp_func_rx_ready(&link);
                const uint8_t        before = link.func_len;
                uint32_t             n   = 0;
                const uint32_t       cap_out = rd8(&r) % 70U;
                const isotp_status_t st  = isotp_receive_functional(&link, outbuf, cap_out, &n);
                if (!was) {
                    CHECK(st == ISOTP_ERR_NO_MESSAGE);
                } else if (cap_out < before) {
                    CHECK(st == ISOTP_ERR_INVALID_LENGTH && isotp_func_rx_ready(&link)); /* stays queued */
                } else {
                    CHECK(st == ISOTP_OK && n == before && n >= 1U && !isotp_func_rx_ready(&link));
                }
            }
            break;
        }
        case 7: { /* the driver reports the last frame sent */
            const uint8_t        before = link.in_flight;
            const isotp_status_t st     = us_clock ? isotp_tx_confirm_us(&link, (uint64_t)now * 1000U + sub_us)
                                                         : isotp_tx_confirm(&link, now);
            CHECK(before == 0U ? st == ISOTP_ERR_NOT_PENDING : st == ISOTP_OK);
            CHECK(link.in_flight == 0U);
            break;
        }
        case 5: /* small time step */
            now += rd8(&r);
            sub_us = (sub_us + rd8(&r) * 4U) % 1000U;
            break;
        default: /* large time step, may cross the 32-bit wrap */
            now += (uint32_t)rd16(&r) * 257U;
            break;
        }
        check_state(&link);
    }
    return 0;
}
