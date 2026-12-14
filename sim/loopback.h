/**
 * @file loopback.h
 * @brief Host-side simulation helper: two ISO-TP links joined by a loopback "bus".
 *
 * Each node's transmitted frames are queued for the other node and delivered one
 * millisecond tick later. Every frame is recorded in a trace, and an optional filter
 * can drop or modify frames to inject faults. Header-only; used by the tests and
 * by tools/isotp_trace. Not part of libcan itself (it is not embedded-target code).
 */
#ifndef SIM_LOOPBACK_H
#define SIM_LOOPBACK_H

#include <string.h>

#include "libcan/isotp.h"

#define SIM_QUEUE 64U
#define SIM_TRACE_MAX 4096U
#define SIM_ERR_LOG 16U
#define SIM_NO_CONFIRM 0xFFFFFFFFU /* confirm_delay: the frame never leaves (lost in the controller) */

typedef struct {
    uint32_t    t_ms;
    uint8_t     from; /* 0 = node A, 1 = node B */
    bool        dropped;
    can_frame_t frame;
} sim_trace_t;

/** Return false to drop the frame; may modify it. seq counts frames from 0. */
typedef bool (*sim_filter_fn)(void *ctx, unsigned seq, unsigned from, can_frame_t *frame);

typedef struct {
    isotp_link_t   node[2];
    can_frame_t    inbox[2][SIM_QUEUE];
    unsigned       head[2], count[2];
    uint32_t       now;
    sim_trace_t    trace[SIM_TRACE_MAX];
    unsigned       n_trace, seq;
    sim_filter_fn  filter;
    void          *filter_ctx;
    isotp_status_t err_log[2][SIM_ERR_LOG]; /* non-OK statuses returned to each node, in order */
    unsigned       n_err[2];
    /* nodes with cfg.tx_confirm: each frame is confirmed (isotp_tx_confirm) and only then delivered,
     * confirm_delay[n] ms after it was handed out (0 = on the next tick; SIM_NO_CONFIRM = never) */
    uint32_t       confirm_delay[2];
    bool           awaiting[2], held_deliver[2];
    uint32_t       confirm_at[2];
    can_frame_t    held[2];
} sim_bus_t;

static inline isotp_status_t sim_init(sim_bus_t *b, const isotp_config_t *cfg_a, uint8_t *rx_a,
                                      uint16_t cap_a, const isotp_config_t *cfg_b, uint8_t *rx_b,
                                      uint16_t cap_b)
{
    memset(b, 0, sizeof *b);
    isotp_status_t st = isotp_init(&b->node[0], cfg_a, rx_a, cap_a);
    if (st != ISOTP_OK) {
        return st;
    }
    return isotp_init(&b->node[1], cfg_b, rx_b, cap_b);
}

static inline void sim_log_err(sim_bus_t *b, unsigned node, isotp_status_t st)
{
    if (st != ISOTP_OK && b->n_err[node] < SIM_ERR_LOG) {
        b->err_log[node][b->n_err[node]++] = st;
    }
}

static inline bool sim_has_err(const sim_bus_t *b, unsigned node, isotp_status_t st)
{
    for (unsigned i = 0; i < b->n_err[node]; i++) {
        if (b->err_log[node][i] == st) {
            return true;
        }
    }
    return false;
}

/** One 1 ms tick: deliver queued frames, then let each node transmit at most one frame. */
static inline void sim_enqueue(sim_bus_t *b, unsigned to, const can_frame_t *f)
{
    if (b->count[to] < SIM_QUEUE) {
        b->inbox[to][(b->head[to] + b->count[to]) % SIM_QUEUE] = *f;
        b->count[to]++;
    }
}

static inline void sim_step(sim_bus_t *b)
{
    for (unsigned n = 0; n < 2U; n++) {
        while (b->count[n] > 0U) {
            const can_frame_t f = b->inbox[n][b->head[n]];
            b->head[n]          = (b->head[n] + 1U) % SIM_QUEUE;
            b->count[n]--;
            sim_log_err(b, n, isotp_on_frame(&b->node[n], &f, b->now));
        }
    }
    for (unsigned n = 0; n < 2U; n++) {
        if (b->awaiting[n] && b->confirm_delay[n] != SIM_NO_CONFIRM && b->now >= b->confirm_at[n]) {
            b->awaiting[n] = false;
            sim_log_err(b, n, isotp_tx_confirm(&b->node[n], b->now));
            if (b->held_deliver[n]) {
                sim_enqueue(b, 1U - n, &b->held[n]); /* on the bus now */
            }
        }
        can_frame_t f;
        bool        have = false;
        sim_log_err(b, n, isotp_poll(&b->node[n], b->now, &f, &have));
        if (!have) {
            continue;
        }
        bool deliver = true;
        if (b->filter != NULL) {
            deliver = b->filter(b->filter_ctx, b->seq, n, &f);
        }
        if (b->n_trace < SIM_TRACE_MAX) {
            sim_trace_t *t = &b->trace[b->n_trace++];
            t->t_ms        = b->now;
            t->from        = (uint8_t)n;
            t->dropped     = !deliver;
            t->frame       = f;
        }
        b->seq++;
        if (b->node[n].cfg.tx_confirm) {
            b->awaiting[n]     = true; /* a frame a timed-out link gave up on is never confirmed */
            b->confirm_at[n]   = b->now + b->confirm_delay[n];
            b->held[n]         = f;
            b->held_deliver[n] = deliver;
        } else if (deliver) {
            sim_enqueue(b, 1U - n, &f);
        }
    }
    b->now++;
}

static inline bool sim_quiet(const sim_bus_t *b)
{
    for (unsigned n = 0; n < 2U; n++) {
        if (b->count[n] > 0U || isotp_tx_busy(&b->node[n]) || b->node[n].fc_pending ||
            b->node[n].in_flight != 0U ||
            b->node[n].rx_state == ISOTP_RX_RECEIVING) {
            return false;
        }
    }
    return true;
}

/** Run until nothing is in flight (or max_ms ticks pass). Returns ticks used. */
static inline uint32_t sim_run_until_quiet(sim_bus_t *b, uint32_t max_ms)
{
    uint32_t used = 0;
    do {
        sim_step(b);
        used++;
    } while (!sim_quiet(b) && used < max_ms);
    return used;
}

static inline void sim_run(sim_bus_t *b, uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        sim_step(b);
    }
}

/** Number of recorded frames from `from` whose PCI type (high nibble) is `pci`. With extended or
 *  mixed addressing the PCI byte comes after the address byte. */
static inline unsigned sim_count(const sim_bus_t *b, unsigned from, unsigned pci)
{
    unsigned       n   = 0;
    const unsigned off = (b->node[from].cfg.addressing == ISOTP_ADDR_NORMAL) ? 0U : 1U;
    for (unsigned i = 0; i < b->n_trace; i++) {
        if (b->trace[i].from == from && (unsigned)(b->trace[i].frame.data[off] >> 4) == pci) {
            n++;
        }
    }
    return n;
}

#endif /* SIM_LOOPBACK_H */
