/*
 * libFuzzer target: two ISO-TP links on the loopback bus (sim/loopback.h) with faults
 * injected from the input. The input chooses message length and content, block size,
 * STmin, padding, direction, each node's frame size (classic 8 bytes or CAN FD 12..64), and a per-frame fault plan: pass, drop, flip a bit
 * in the low nibble of the first byte (sequence number, SF length, FC status), or flip a byte.
 *
 * Invariants (abort() on violation):
 *   - the bus always goes quiet within a bounded number of ticks (no livelock);
 *   - with NO fault applied, the message arrives byte-for-byte and neither node
 *     reports an error;
 *   - with faults, a delivered message is never longer than max(sent length, 7): damage can
 *     shorten a message, or lengthen a single frame up to its 7-byte maximum, never more;
 *   - after quiet, neither node is still busy or receiving.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "loopback.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "CHECK failed: %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)
#define MAX_MSG 5000U /* above 4095 the first frame uses the 32-bit length escape */
#define RX_MAX 8192U

static sim_bus_t bus;
static uint8_t   rxa[RX_MAX], rxb[RX_MAX];
static uint8_t   msg[MAX_MSG], got[RX_MAX];

typedef struct {
    const uint8_t *plan;
    size_t         n;
    unsigned       faults;
} plan_t;

static bool fault_filter(void *ctx, unsigned seq, unsigned from, can_frame_t *f)
{
    plan_t *p = ctx;
    const isotp_config_t *c = &bus.node[from].cfg;
    CHECK(f->fd == (c->tx_dl > 8U) && f->brs == (f->fd && c->brs)); /* each frame in its sender's format */
    if (seq >= p->n) {
        return true;
    }
    switch (p->plan[seq] & 3U) {
    case 1: /* drop */
        p->faults++;
        return false;
    case 2: /* damage the sequence number / PCI low nibble */
        f->data[0] ^= (uint8_t)(1U << ((p->plan[seq] >> 2) & 3U));
        p->faults++;
        return true;
    case 3: /* flip a payload byte (any index but the first) */
        f->data[1U + (((p->plan[seq] >> 2) & 7U) % (f->dlc > 1U ? (unsigned)f->dlc - 1U : 1U))] ^= 0x5AU;
        p->faults++;
        return true;
    default:
        return true;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 8U) {
        return 0;
    }
    const uint16_t len  = (uint16_t)(1U + ((((unsigned)data[0] << 8) | data[1]) % MAX_MSG));
    const uint8_t  bs   = data[2];
    const uint8_t  smin_sel = data[3] % 6U;
    const uint8_t  smin_tab[6] = {0, 1, 3, 0xF1, 0xF9, 0x10};
    const bool     pad  = (data[4] & 1U) != 0U;
    const unsigned from = (data[4] >> 1) & 1U;
    const uint8_t  seed = data[5];

    isotp_config_t ca, cb;
    if (isotp_config_default(&ca, 0x7E0U, 0x7E8U) != ISOTP_OK ||
        isotp_config_default(&cb, 0x7E8U, 0x7E0U) != ISOTP_OK) {
        abort();
    }
    static const uint8_t dl_tab[8] = {8, 12, 16, 20, 24, 32, 48, 64};
    ca.pad_enabled = cb.pad_enabled = pad;
    ca.tx_dl                        = dl_tab[(data[4] >> 2) & 7U];
    cb.tx_dl                        = dl_tab[(data[4] >> 5) & 7U];
    /* the receiving node's advertised flow control rules the sender */
    isotp_config_t *rxcfg = from == 0U ? &cb : &ca;
    rxcfg->block_size     = bs;
    rxcfg->stmin          = smin_tab[smin_sel];
    /* addressing from the top bits of data[5]: 1 extended, 2 mixed, else normal */
    const unsigned mode = (unsigned)(data[5] >> 6);
    if (mode == 1U) {
        ca.addressing = cb.addressing = ISOTP_ADDR_EXTENDED;
        ca.tx_addr = 0x55U; ca.rx_addr = 0xF1U;
        cb.tx_addr = 0xF1U; cb.rx_addr = 0x55U;
    } else if (mode == 2U) {
        ca.addressing = cb.addressing = ISOTP_ADDR_MIXED;
        ca.tx_addr = ca.rx_addr = cb.tx_addr = cb.rx_addr = 0x99U;
    }
    /* bit-rate switch on each CAN FD sender, from data[3] (its low bits pick STmin) */
    ca.brs = ca.tx_dl > 8U && (data[3] & 0x40U) != 0U;
    cb.brs = cb.tx_dl > 8U && (data[3] & 0x80U) != 0U;
    ca.n_bs_ms = cb.n_bs_ms = 300U; /* short, so lost frames end quickly */
    /* transmit confirmation on both nodes, from data[5] bit 5: each frame confirmed 1..4 ms after it was handed
     * out (the bus fault plan can still drop it after that) */
    if ((data[5] & 0x20U) != 0U) {
        ca.tx_confirm = cb.tx_confirm = true;
        ca.n_as_ms = cb.n_as_ms = ca.n_ar_ms = cb.n_ar_ms = 300U;
    }
    ca.n_cr_ms = cb.n_cr_ms = 300U;

    CHECK(sim_init(&bus, &ca, rxa, sizeof rxa, &cb, rxb, sizeof rxb) == ISOTP_OK);
    bus.confirm_delay[0] = bus.confirm_delay[1] = data[5] & 3U;
    plan_t plan = {data + 6, size - 6U, 0};
    bus.filter     = fault_filter;
    bus.filter_ctx = &plan;
    for (unsigned i = 0; i < len; i++) {
        msg[i] = (uint8_t)(seed + i * 31U);
    }
    CHECK(isotp_send(&bus.node[from], msg, len, 0) == ISOTP_OK);

    /* Bound: a fault can turn the advertised STmin into anything up to 127 ms (a flipped FC byte), so the
     * worst case is every CF of the longest message (5000 bytes / 6 per CF with an address byte = 834 CFs)
     * at 127 ms (+ up to 3 ms waiting for each confirmation), about 109 s,
     * plus 300 ms timers. 150 s leaves margin; a livelock would still never go quiet. */
#define QUIET_BOUND_MS 150000U
    const uint32_t used = sim_run_until_quiet(&bus, QUIET_BOUND_MS);
    CHECK(used < QUIET_BOUND_MS);
    CHECK(sim_quiet(&bus));
    CHECK(!isotp_tx_busy(&bus.node[from]));

    uint32_t n = 0;
    const isotp_status_t st = isotp_receive(&bus.node[1U - from], got, (uint32_t)sizeof got, &n);
    if (plan.faults == 0U) {
        CHECK(st == ISOTP_OK && n == len && memcmp(got, msg, len) == 0);
        CHECK(bus.n_err[0] == 0U && bus.n_err[1] == 0U);
    } else if (st == ISOTP_OK) {
        /* ISO-TP has no checksum: a flipped single-frame length nibble in a padded 8-byte frame can
         * grow the message up to the 7-byte single-frame maximum; nothing can exceed that or len */
        CHECK(n >= 1U && n <= (len > 7U ? len : 7U));
    }
    return 0;
}
