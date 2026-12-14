/* ISO-TP: segmentation, reassembly and flow control, on a loopback bus and on a bare link.
 * Expected frame counts, timings and sequence numbers are worked out from the protocol
 * rules in the comments, not copied from the implementation. */
#include <string.h>

#include "unity.h"
#include "loopback.h"

#define PCI_SF 0U
#define PCI_FF 1U
#define PCI_FC 3U
#define PCI_CF 2U

static sim_bus_t       bus;
static uint8_t         rxa[4095], rxb[4095];
static isotp_config_t  ca, cb;
static uint8_t         msg[20000], got[20000];
static uint8_t         big_a[20000], big_b[20000]; /* receive buffers for messages above 4095 bytes */

#define OK(x) TEST_ASSERT_EQUAL_INT(ISOTP_OK, (x))

void setUp(void)
{
    /* A transmits on 0x7E0 and listens on 0x7E8; B is the mirror image. */
    OK(isotp_config_default(&ca, 0x7E0U, 0x7E8U));
    OK(isotp_config_default(&cb, 0x7E8U, 0x7E0U));
}
void tearDown(void) {}

static void start(void)
{
    OK(sim_init(&bus, &ca, rxa, (uint16_t)sizeof rxa, &cb, rxb, (uint16_t)sizeof rxb));
}

static void fill(uint8_t *p, uint32_t len, unsigned seed)
{
    for (unsigned i = 0; i < len; i++) {
        p[i] = (uint8_t)(seed * 31U + i * 7U + (i >> 8));
    }
}

static unsigned ceil_div(unsigned a, unsigned b)
{
    return (a + b - 1U) / b;
}

/* node `from` sends `len` bytes; the peer must receive exactly the same bytes. */
static void transfer_ok(unsigned from, uint32_t len, unsigned seed)
{
    fill(msg, len, seed);
    OK(isotp_send(&bus.node[from], msg, len, bus.now));
    sim_run_until_quiet(&bus, 10000U);
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
    TEST_ASSERT_FALSE(isotp_tx_busy(&bus.node[from]));
    uint32_t n = 0;
    memset(got, 0, sizeof got);
    OK(isotp_receive(&bus.node[1U - from], got, (uint32_t)sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(len, n);
    TEST_ASSERT_EQUAL_MEMORY(msg, got, len);
}

/* ---------------------------------------------------------------- single frame */
static void test_single_frame_all_lengths_padded_and_unpadded(void)
{
    for (int pad = 0; pad < 2; pad++) {
        for (uint16_t len = 1; len <= 7; len++) {
            ca.pad_enabled = cb.pad_enabled = (pad != 0);
            start();
            transfer_ok(0, len, len);
            TEST_ASSERT_EQUAL_UINT(1, bus.n_trace); /* exactly one frame, no flow control */
            const can_frame_t *f = &bus.trace[0].frame;
            TEST_ASSERT_EQUAL_HEX8(len, f->data[0]); /* PCI: type 0, length in low nibble */
            TEST_ASSERT_EQUAL_UINT8(pad ? 8 : (1 + len), f->dlc);
            TEST_ASSERT_EQUAL_HEX32(0x7E0, f->id);
            if (pad && len < 7) {
                TEST_ASSERT_EQUAL_HEX8(0xCC, f->data[7]);
            }
        }
    }
}

/* ---------------------------------------------------------------- multi frame */
static void test_multi_frame_all_lengths_8_to_300(void)
{
    for (uint16_t len = 8; len <= 300; len++) {
        start();
        transfer_ok(0, len, len);
        /* FF carries 6 bytes, every CF 7. BS = 0: one FC, then all CFs. */
        TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, PCI_FF));
        TEST_ASSERT_EQUAL_UINT(ceil_div((unsigned)len - 6U, 7U), sim_count(&bus, 0, PCI_CF));
        TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 1, PCI_FC));
    }
}

static void test_multi_frame_large_lengths_up_to_4095(void)
{
    const uint16_t lens[] = {301, 500, 1000, 2047, 2048, 3000, 4000, 4094, 4095};
    for (unsigned i = 0; i < sizeof lens / sizeof lens[0]; i++) {
        start();
        transfer_ok(i & 1U, lens[i], i);
        const unsigned from = i & 1U;
        TEST_ASSERT_EQUAL_UINT(ceil_div((unsigned)lens[i] - 6U, 7U), sim_count(&bus, from, PCI_CF));
    }
}

static void test_ff_length_field_encoding(void)
{
    start();
    fill(msg, 0x0ABC, 1);
    OK(isotp_send(&bus.node[0], msg, 0x0ABC, 0));
    sim_step(&bus);
    const can_frame_t *f = &bus.trace[0].frame;
    TEST_ASSERT_EQUAL_HEX8(0x1A, f->data[0]); /* type 1, length bits 11..8 = 0xA */
    TEST_ASSERT_EQUAL_HEX8(0xBC, f->data[1]);
    TEST_ASSERT_EQUAL_MEMORY(msg, &f->data[2], 6);
}

static void test_sequence_numbers_wrap_after_15(void)
{
    start();
    transfer_ok(0, 200, 5); /* 194 / 7 -> 28 CFs: SN 1..15, 0, 1..12 */
    unsigned expect = 1, seen = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 0 && (bus.trace[i].frame.data[0] >> 4) == PCI_CF) {
            TEST_ASSERT_EQUAL_UINT(expect, bus.trace[i].frame.data[0] & 0xFU);
            expect = (expect + 1U) & 0xFU;
            seen++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(28, seen);
}

static void test_unpadded_multi_frame_last_cf_is_short(void)
{
    ca.pad_enabled = cb.pad_enabled = false;
    start();
    transfer_ok(0, 20, 3); /* 6 in the FF, then 7, then 7: all full. Use 18 for a short tail */
    start();
    transfer_ok(0, 18, 3); /* 6 + 7 + 5: last CF carries 5 bytes -> dlc 6 */
    unsigned last = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 0) last = i;
    }
    TEST_ASSERT_EQUAL_UINT8(6, bus.trace[last].frame.dlc);
}

/* ---------------------------------------------------------------- flow control */
static void test_block_size_controls_number_of_flow_control_frames(void)
{
    const uint8_t  sizes[] = {1, 2, 3, 7, 15, 255};
    const uint16_t lens[]  = {20, 100, 1000};
    for (unsigned s = 0; s < sizeof sizes; s++) {
        for (unsigned l = 0; l < 3; l++) {
            cb.block_size = sizes[s]; /* B receives, so B's BS is what A must obey */
            start();
            transfer_ok(0, lens[l], s);
            const unsigned cfs = ceil_div((unsigned)lens[l] - 6U, 7U);
            /* one FC to start, then one after every full block that is not the last */
            TEST_ASSERT_EQUAL_UINT(1U + (cfs - 1U) / sizes[s], sim_count(&bus, 1, PCI_FC));
            TEST_ASSERT_EQUAL_UINT(cfs, sim_count(&bus, 0, PCI_CF));
        }
    }
}

static void test_flow_control_frame_contents(void)
{
    cb.block_size = 4;
    cb.stmin      = 0x0A;
    start();
    transfer_ok(0, 50, 9);
    const can_frame_t *fc = NULL;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 1) { fc = &bus.trace[i].frame; break; }
    }
    TEST_ASSERT_NOT_NULL(fc);
    TEST_ASSERT_EQUAL_HEX8(0x30, fc->data[0]); /* FC, flow status CTS */
    TEST_ASSERT_EQUAL_HEX8(4, fc->data[1]);
    TEST_ASSERT_EQUAL_HEX8(0x0A, fc->data[2]);
    TEST_ASSERT_EQUAL_HEX32(0x7E8, fc->id);
}

static void check_stmin(uint8_t raw, unsigned expected_ms)
{
    cb.stmin = raw;
    start();
    transfer_ok(0, 60, raw); /* 8 CFs */
    unsigned prev = 0, have_prev = 0, cfs = 0, fc_time = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        const sim_trace_t *t = &bus.trace[i];
        if (t->from == 1) fc_time = t->t_ms;
        if (t->from == 0 && (t->frame.data[0] >> 4) == PCI_CF) {
            if (have_prev) {
                /* poll granularity is 1 ms, so the gap is exactly max(STmin, 1) */
                TEST_ASSERT_EQUAL_UINT(expected_ms, t->t_ms - prev);
            } else {
                TEST_ASSERT_TRUE(t->t_ms > fc_time); /* first CF only after the FC arrived */
            }
            prev = t->t_ms; have_prev = 1; cfs++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(8, cfs);
}

static void test_stmin_is_respected(void)
{
    check_stmin(0x00, 1);  /* 0 ms: limited only by the 1 ms tick */
    check_stmin(0x01, 1);
    check_stmin(0x05, 5);
    check_stmin(0x14, 20);
    check_stmin(0x7F, 127);
    check_stmin(0xF1, 1);  /* 100 us rounded up to one tick */
    check_stmin(0xF9, 1);  /* 900 us rounded up to one tick */
}

static void test_full_duplex_both_directions_at_once(void)
{
    start();
    uint8_t m2[600];
    fill(msg, 300, 1);
    fill(m2, 600, 2);
    OK(isotp_send(&bus.node[0], msg, 300, 0));
    OK(isotp_send(&bus.node[1], m2, 600, 0));
    sim_run_until_quiet(&bus, 10000U);
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
    uint32_t n = 0;
    OK(isotp_receive(&bus.node[1], got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(300, n);
    TEST_ASSERT_EQUAL_MEMORY(msg, got, 300);
    OK(isotp_receive(&bus.node[0], got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(600, n);
    TEST_ASSERT_EQUAL_MEMORY(m2, got, 600);
}

static void test_back_to_back_messages(void)
{
    start();
    for (unsigned i = 0; i < 20; i++) {
        transfer_ok(i & 1U, (uint16_t)(1U + i * 37U), i);
    }
}

static void test_timestamps_wrap_around_32_bit(void)
{
    cb.stmin = 3;
    start();
    /* 120 bytes = FF + 17 CFs at 3 ms spacing, about 55 ms in total. Start 20 ms before the
     * 32-bit wrap so the clock crosses zero while the sender is waiting out STmin. */
    bus.now = 0xFFFFFFECU;
    transfer_ok(0, 120, 4);
    TEST_ASSERT_TRUE(bus.now < 0x1000U); /* proves the clock really wrapped */
}

/* ---------------------------------------------------------------- timeouts and aborts */
static bool drop_from_node1(void *ctx, unsigned seq, unsigned from, can_frame_t *f)
{
    (void)ctx; (void)seq; (void)f;
    return from != 1U;
}

static void test_timeout_waiting_for_flow_control(void)
{
    start();
    bus.filter = drop_from_node1; /* the FC never arrives */
    fill(msg, 20, 1);
    OK(isotp_send(&bus.node[0], msg, 20, 0));
    sim_run(&bus, 1000); /* ticks 0..999: FF went out at t=0, N_Bs = 1000 ms */
    TEST_ASSERT_FALSE(sim_has_err(&bus, 0, ISOTP_ERR_TIMEOUT_BS));
    TEST_ASSERT_TRUE(isotp_tx_busy(&bus.node[0]));
    sim_step(&bus); /* t = 1000 */
    TEST_ASSERT_TRUE(sim_has_err(&bus, 0, ISOTP_ERR_TIMEOUT_BS));
    TEST_ASSERT_FALSE(isotp_tx_busy(&bus.node[0]));
    OK(isotp_send(&bus.node[0], msg, 5, bus.now)); /* usable again */
}

static bool drop_cfs(void *ctx, unsigned seq, unsigned from, can_frame_t *f)
{
    (void)ctx; (void)seq;
    return !(from == 0U && (f->data[0] >> 4) == PCI_CF);
}

static void test_timeout_waiting_for_consecutive_frame(void)
{
    start();
    bus.filter = drop_cfs;
    fill(msg, 100, 1);
    OK(isotp_send(&bus.node[0], msg, 100, 0));
    sim_run(&bus, 900);
    TEST_ASSERT_FALSE(sim_has_err(&bus, 1, ISOTP_ERR_TIMEOUT_CR));
    sim_run(&bus, 300);
    TEST_ASSERT_TRUE(sim_has_err(&bus, 1, ISOTP_ERR_TIMEOUT_CR));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, bus.node[1].rx_state);
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));
}

/* The filter type may modify frames; this one only reads. */
// cppcheck-suppress constParameterCallback
static bool drop_sn2_once(void *ctx, unsigned seq, unsigned from, can_frame_t *f)
{
    (void)seq;
    bool *done = ctx;
    if (!*done && from == 0U && (f->data[0] >> 4) == PCI_CF && (f->data[0] & 0xFU) == 2U) {
        *done = true;
        return false;
    }
    return true;
}

static void test_lost_consecutive_frame_aborts_reception(void)
{
    start();
    bool done  = false;
    bus.filter = drop_sn2_once;
    bus.filter_ctx = &done;
    fill(msg, 100, 7);
    OK(isotp_send(&bus.node[0], msg, 100, 0));
    sim_run_until_quiet(&bus, 5000);
    TEST_ASSERT_TRUE(sim_has_err(&bus, 1, ISOTP_ERR_WRONG_SN)); /* SN 3 arrived, 2 expected */
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));            /* nothing delivered */
    TEST_ASSERT_FALSE(isotp_tx_busy(&bus.node[0]));
    /* the link recovers: a fresh message goes through */
    bus.filter = NULL;
    bus.n_err[0] = bus.n_err[1] = 0;
    transfer_ok(0, 64, 8);
}

static void test_receiver_overflow_is_reported_to_sender(void)
{
    start();
    OK(isotp_init(&bus.node[1], &cb, rxb, 100)); /* B can only hold 100 bytes */
    fill(msg, 200, 1);
    OK(isotp_send(&bus.node[0], msg, 200, 0));
    sim_run_until_quiet(&bus, 2000);
    TEST_ASSERT_TRUE(sim_has_err(&bus, 1, ISOTP_ERR_RX_OVERFLOW));
    TEST_ASSERT_TRUE(sim_has_err(&bus, 0, ISOTP_ERR_PEER_OVERFLOW));
    TEST_ASSERT_FALSE(isotp_tx_busy(&bus.node[0]));
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));
    TEST_ASSERT_EQUAL_UINT(0, sim_count(&bus, 0, PCI_CF)); /* no CF was ever sent */
    /* a message that fits still works */
    bus.n_err[0] = bus.n_err[1] = 0;
    fill(msg, 100, 2);
    OK(isotp_send(&bus.node[0], msg, 100, bus.now));
    sim_run_until_quiet(&bus, 2000);
    uint32_t n = 0;
    OK(isotp_receive(&bus.node[1], got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(100, n);
}

/* ---------------------------------------------------------------- bare-link tests */
static isotp_link_t L;
static uint8_t      lbuf[4095];

static can_frame_t mkf(uint32_t id, uint8_t dlc, const uint8_t *d)
{
    can_frame_t f;
    memset(&f, 0, sizeof f);
    f.id  = id;
    f.dlc = dlc;
    if (dlc > 0U && dlc <= 8U) memcpy(f.data, d, dlc);
    return f;
}

/* L transmits on 0x7E8 and listens on 0x7E0 (it plays node B). */
static void link_init(void)
{
    OK(isotp_init(&L, &cb, lbuf, sizeof lbuf));
}

static can_frame_t poll_frame(uint32_t now, bool *have)
{
    can_frame_t f;
    memset(&f, 0, sizeof f);
    OK(isotp_poll(&L, now, &f, have));
    return f;
}

static void feed(uint8_t dlc, const uint8_t *d, isotp_status_t want)
{
    const can_frame_t f = mkf(0x7E0, dlc, d);
    TEST_ASSERT_EQUAL_INT(want, isotp_on_frame(&L, &f, 0));
}

static void test_flow_control_wait_frames_then_clear_to_send(void)
{
    link_init();
    fill(msg, 20, 1);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(0, &have); /* FF */
    TEST_ASSERT_TRUE(have);
    const uint8_t wait[3] = {0x31, 0, 0}, cts[3] = {0x30, 0, 0};
    const can_frame_t w = mkf(0x7E0, 3, wait), c = mkf(0x7E0, 3, cts);
    OK(isotp_on_frame(&L, &w, 100));
    OK(isotp_on_frame(&L, &w, 200));
    OK(isotp_on_frame(&L, &w, 300));
    (void)poll_frame(300, &have);
    TEST_ASSERT_FALSE(have); /* still waiting */
    OK(isotp_on_frame(&L, &c, 400));
    const can_frame_t cf = poll_frame(400, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x21, cf.data[0]);
}

static void test_wait_frames_restart_the_timer(void)
{
    link_init();
    fill(msg, 20, 1);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    const uint8_t wait[3] = {0x31, 0, 0};
    const can_frame_t w = mkf(0x7E0, 3, wait);
    OK(isotp_on_frame(&L, &w, 900)); /* N_Bs now ends at 1900, not 1000 */
    OK(isotp_poll(&L, 1500, &(can_frame_t){0}, &have));
    TEST_ASSERT_TRUE(isotp_tx_busy(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_BS, isotp_poll(&L, 1900, &(can_frame_t){0}, &have));
}

static void test_too_many_wait_frames(void)
{
    cb.wft_max = 2;
    link_init();
    fill(msg, 20, 1);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    const uint8_t wait[3] = {0x31, 0, 0};
    const can_frame_t w = mkf(0x7E0, 3, wait);
    OK(isotp_on_frame(&L, &w, 1));
    OK(isotp_on_frame(&L, &w, 2));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_WFT_EXCEEDED, isotp_on_frame(&L, &w, 3));
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
}

static void test_wait_frame_limit_holds_at_the_8_bit_maximum(void)
{
    /* wft_max = 255: the 255 WAIT frames are tolerated and the 256th ends the send. */
    cb.wft_max = 255;
    link_init();
    fill(msg, 20, 1);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    const uint8_t wait[3] = {0x31, 0, 0};
    const can_frame_t w = mkf(0x7E0, 3, wait);
    for (unsigned i = 0; i < 255U; i++) {
        OK(isotp_on_frame(&L, &w, 1));
    }
    TEST_ASSERT_TRUE(isotp_tx_busy(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_WFT_EXCEEDED, isotp_on_frame(&L, &w, 1));
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
}

static void test_reserved_flow_status_aborts_send(void)
{
    link_init();
    fill(msg, 20, 1);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    const uint8_t bad[3] = {0x33, 0, 0};
    feed(3, bad, ISOTP_ERR_INVALID_FS);
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
}

static void test_reserved_stmin_is_treated_as_127_ms(void)
{
    link_init();
    fill(msg, 30, 1);
    OK(isotp_send(&L, msg, 30, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    const uint8_t fc[3] = {0x30, 0, 0x80}; /* 0x80 is reserved */
    feed(3, fc, ISOTP_OK);
    (void)poll_frame(0, &have);
    TEST_ASSERT_TRUE(have); /* CF 1 at once */
    (void)poll_frame(126, &have);
    TEST_ASSERT_FALSE(have);
    (void)poll_frame(127, &have);
    TEST_ASSERT_TRUE(have); /* CF 2 after 127 ms */
}

static void test_unexpected_frames_are_ignored(void)
{
    link_init();
    const uint8_t cf[8] = {0x21, 1, 2, 3, 4, 5, 6, 7}, fc[3] = {0x30, 0, 0};
    feed(8, cf, ISOTP_OK); /* CF with no reception in progress */
    feed(3, fc, ISOTP_OK); /* FC with no send in progress */
    TEST_ASSERT_FALSE(isotp_rx_ready(&L));
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
    bool have = true;
    (void)poll_frame(0, &have);
    TEST_ASSERT_FALSE(have);
}

static void test_malformed_frames_return_errors_and_change_nothing(void)
{
    link_init();
    const uint8_t sf0[8] = {0x00, 1, 2, 3, 4, 5, 6, 7};       /* SF length 0 */
    const uint8_t sf8[8] = {0x08, 1, 2, 3, 4, 5, 6, 7};       /* SF length 8: impossible on classic CAN */
    const uint8_t sf5[3] = {0x05, 1, 2};                      /* says 5 bytes, frame holds 2 */
    const uint8_t ff7[8] = {0x10, 0x07, 1, 2, 3, 4, 5, 6};    /* FF for 7 bytes: must be an SF */
    const uint8_t ff0[8] = {0x10, 0x00, 0, 0, 0x0F, 0xFF, 5, 6}; /* escape used for 4095: not allowed */
    const uint8_t ffs[5] = {0x10, 0x20, 1, 2, 3};             /* FF shorter than 8 bytes */
    const uint8_t unk[8] = {0x40, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t unk2[1] = {0xF0};
    feed(8, sf0, ISOTP_ERR_INVALID_FRAME);
    feed(8, sf8, ISOTP_ERR_INVALID_FRAME);
    feed(3, sf5, ISOTP_ERR_INVALID_FRAME);
    feed(8, ff7, ISOTP_ERR_INVALID_FRAME);
    feed(8, ff0, ISOTP_ERR_INVALID_FRAME);
    feed(5, ffs, ISOTP_ERR_INVALID_FRAME);
    feed(8, unk, ISOTP_ERR_INVALID_FRAME);
    feed(1, unk2, ISOTP_ERR_INVALID_FRAME);
    feed(0, NULL, ISOTP_ERR_INVALID_FRAME); /* no PCI byte at all */
    can_frame_t big = mkf(0x7E0, 8, sf0);
    big.dlc         = 9; /* not a classic CAN frame */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &big, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, L.rx_state);
    TEST_ASSERT_FALSE(L.fc_pending);
}

static void test_frames_for_other_ids_are_ignored(void)
{
    link_init();
    const uint8_t sf[2] = {0x01, 0x55};
    can_frame_t   f     = mkf(0x123, 2, sf);
    OK(isotp_on_frame(&L, &f, 0));
    f = mkf(0x7E0, 2, sf);
    f.extended = true; /* same number, wrong frame format */
    OK(isotp_on_frame(&L, &f, 0));
    TEST_ASSERT_FALSE(isotp_rx_ready(&L));
    f.extended = false;
    OK(isotp_on_frame(&L, &f, 0));
    TEST_ASSERT_TRUE(isotp_rx_ready(&L));
}

static void test_cf_with_dlc_too_short_aborts(void)
{
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6}; /* 20 bytes */
    const uint8_t cf[3] = {0x21, 1, 2};                   /* 7 bytes needed, 2 present */
    feed(8, ff, ISOTP_OK);
    feed(3, cf, ISOTP_ERR_INVALID_FRAME);
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, L.rx_state);
}

/* A new SF or FF that replaces a reception in progress is reported (N_UNEXP_PDU), and the new
 * message is still accepted. Nothing is reported when no reception was in progress. */
static void test_unexpected_pdu_reported_when_new_message_replaces_reception(void)
{
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    const uint8_t ff2[8] = {0x10, 0x0F, 9, 9, 9, 9, 9, 9};
    const uint8_t sf[3] = {0x02, 0xAA, 0xBB};
    uint32_t      n     = 0;
    link_init();
    feed(3, sf, ISOTP_OK); /* idle: nothing replaced */
    OK(isotp_receive(&L, got, sizeof got, &n));
    feed(8, ff, ISOTP_OK); /* idle: nothing replaced */
    feed(8, ff2, ISOTP_ERR_UNEXP_PDU); /* FF replaces FF */
    TEST_ASSERT_TRUE(L.fc_pending); /* the new message gets its flow control */
    TEST_ASSERT_EQUAL_UINT32(15, L.rx_len);
    feed(3, sf, ISOTP_ERR_UNEXP_PDU); /* SF replaces FF */
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(2, n);
    feed(3, sf, ISOTP_OK); /* the reception is over: reported once only */
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_STRING("new message replaced a reception in progress",
                             isotp_strerror(ISOTP_ERR_UNEXP_PDU));
}

/* The functional single frame is a separate message and does not replace a physical reception. */
static void test_unexpected_pdu_not_reported_for_stray_frames(void)
{
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    const uint8_t cf[8] = {0x21, 1, 2, 3, 4, 5, 6, 7};
    link_init();
    feed(8, cf, ISOTP_OK); /* stray CF while idle */
    feed(8, ff, ISOTP_OK);
    feed(8, cf, ISOTP_OK); /* a CF in sequence is no replacement */
}

/* Microsecond clock: STmin 0xF1..0xF9 is honoured exactly; the ms functions still round it up to 1 ms. */
static uint64_t first_cf_at_us;
static uint32_t cfs_by_us(uint8_t stmin, bool us_clock, uint64_t step_us, uint64_t until_us, uint64_t *first_gap)
{
    uint32_t cfs = 0;
    uint64_t last = 0;
    bool     have = false;
    can_frame_t f;
    const uint8_t fc[3] = {0x30, 0, stmin};
    const can_frame_t fcf = mkf(0x7E0, 3, fc);
    link_init();
    fill(msg, 40, 1);
    OK(isotp_send(&L, msg, 40, 0));
    OK(us_clock ? isotp_poll_us(&L, 0, &f, &have) : isotp_poll(&L, 0, &f, &have)); /* FF */
    OK(us_clock ? isotp_on_frame_us(&L, &fcf, 0) : isotp_on_frame(&L, &fcf, 0));
    *first_gap = 0;
    for (uint64_t t = 0; t <= until_us; t += step_us) {
        OK(us_clock ? isotp_poll_us(&L, t, &f, &have) : isotp_poll(&L, (uint32_t)(t / 1000U), &f, &have));
        if (have) {
            if (cfs == 0U) {
                first_cf_at_us = t;
            }
            if (cfs == 1U) {
                *first_gap = t - last;
            }
            cfs++;
            last = t;
        }
    }
    return cfs;
}

static void test_microsecond_clock_honours_exact_stmin(void)
{
    uint64_t gap = 0;
    for (uint8_t raw = 0xF1; raw <= 0xF9; raw++) {
        const uint64_t want = (uint64_t)(raw - 0xF0U) * 100U;
        (void)cfs_by_us(raw, true, 50U, 5000U, &gap);
        TEST_ASSERT_EQUAL_UINT64(want, gap); /* exactly 100..900 us after the previous CF */
        TEST_ASSERT_EQUAL_UINT64(0U, first_cf_at_us); /* the first CF of a block goes out at once */
    }
    (void)cfs_by_us(0x05, true, 100U, 40000U, &gap);
    TEST_ASSERT_EQUAL_UINT64(5000U, gap); /* whole milliseconds are exact too */
    /* the ms functions: 100 us is rounded up to 1 ms, as documented */
    (void)cfs_by_us(0xF1, false, 100U, 40000U, &gap);
    TEST_ASSERT_EQUAL_UINT64(1000U, gap);
    /* reserved values mean 127 ms on both clocks */
    (void)cfs_by_us(0x80, true, 1000U, 500000U, &gap);
    TEST_ASSERT_EQUAL_UINT64(127000U, gap);
}

static void test_microsecond_clock_runs_the_millisecond_timers(void)
{
    can_frame_t f;
    bool        have = false;
    link_init();
    fill(msg, 40, 1);
    OK(isotp_send(&L, msg, 40, 0));
    OK(isotp_poll_us(&L, 5000U, &f, &have)); /* FF at 5 ms, N_Bs starts */
    TEST_ASSERT_TRUE(have);
    OK(isotp_poll_us(&L, 5000U + (uint64_t)L.cfg.n_bs_ms * 1000U - 1U, &f, &have));
    TEST_ASSERT_FALSE(have); /* one microsecond early: no timeout yet (ms resolution) */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_BS, isotp_poll_us(&L, 5000U + (uint64_t)L.cfg.n_bs_ms * 1000U, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_poll_us(NULL, 0, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_on_frame_us(NULL, &f, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_tx_confirm_us(NULL, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NOT_PENDING, isotp_tx_confirm_us(&L, 0));
}

static void test_single_frame_interrupts_multi_frame_reception(void)
{
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    const uint8_t sf[3] = {0x02, 0xAA, 0xBB};
    const uint8_t cf[8] = {0x21, 1, 2, 3, 4, 5, 6, 7};
    feed(8, ff, ISOTP_OK);
    bool have = false;
    (void)poll_frame(0, &have); /* the FC for the FF goes out */
    TEST_ASSERT_TRUE(have);
    feed(3, sf, ISOTP_ERR_UNEXP_PDU); /* the SF replaces the multi-frame message: reported, still accepted */
    feed(8, cf, ISOTP_OK); /* stray CF: ignored */
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(2, n);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[0]);
    TEST_ASSERT_EQUAL_HEX8(0xBB, got[1]);
}

static void test_message_overrun_is_reported_and_old_message_kept(void)
{
    link_init();
    const uint8_t a[2] = {0x01, 0x11}, b[2] = {0x01, 0x22};
    feed(2, a, ISOTP_OK);
    feed(2, b, ISOTP_ERR_RX_OVERRUN);
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_EQUAL_HEX8(0x11, got[0]);
    feed(2, b, ISOTP_OK); /* free again */
}

static void test_single_frame_after_multi_frame_leaves_consistent_counters(void)
{
    /* Found by fuzzing: a SF used to leave rx_off at the previous message's length. */
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    const uint8_t cf1[8] = {0x21, 7, 8, 9, 10, 11, 12, 13}, cf2[8] = {0x22, 14, 15, 16, 17, 18, 19, 20};
    feed(8, ff, ISOTP_OK);
    feed(8, cf1, ISOTP_OK);
    feed(8, cf2, ISOTP_OK);
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(20, n);
    const uint8_t sf[4] = {0x03, 0xA1, 0xA2, 0xA3};
    feed(4, sf, ISOTP_OK);
    TEST_ASSERT_TRUE(L.rx_off <= L.rx_len);
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(3, n);
}

static void test_receive_buffer_too_small_keeps_message(void)
{
    link_init();
    uint32_t n = 0;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NO_MESSAGE, isotp_receive(&L, got, sizeof got, &n));
    const uint8_t sf[4] = {0x03, 1, 2, 3};
    feed(4, sf, ISOTP_OK);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_receive(&L, got, 2, &n));
    TEST_ASSERT_TRUE(isotp_rx_ready(&L));
    OK(isotp_receive(&L, got, 3, &n));
    TEST_ASSERT_EQUAL_UINT32(3, n);
}

static void test_send_argument_checks(void)
{
    link_init();
    fill(msg, 4095, 1); /* send(0) must fail on the length alone, before reading any data */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send(&L, msg, 0, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_send(&L, NULL, 5, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_send(NULL, msg, 5, 0));
    OK(isotp_send(&L, msg, 4095, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_BUSY, isotp_send(&L, msg, 5, 0));
    bool have = false;
    can_frame_t f;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_poll(NULL, 0, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_poll(&L, 0, NULL, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_poll(&L, 0, &f, NULL));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_on_frame(NULL, &f, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_on_frame(&L, NULL, 0));
    uint32_t n;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive(&L, NULL, 5, &n));
}

static void test_config_validation(void)
{
    isotp_config_t c;
    isotp_link_t   l;
    uint8_t        buf[16];
    OK(isotp_config_default(&c, 0x100, 0x200));
    OK(isotp_init(&l, &c, buf, sizeof buf));
    c.rx_id = c.tx_id;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x800, 0x200)); /* 12-bit id in a standard config */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    c.extended = true;
    OK(isotp_init(&l, &c, buf, sizeof buf));
    c.tx_id = 0x20000000U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    c.stmin = 0x80;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    c.stmin = 0xFA;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    c.stmin = 0xF5;
    OK(isotp_init(&l, &c, buf, sizeof buf));
    c.n_bs_ms = 0;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    c.n_cr_ms = 0x80000000U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_init(&l, &c, NULL, 8));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_init(NULL, &c, buf, 8));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_config_default(NULL, 1, 2));
    TEST_ASSERT_NOT_NULL(isotp_strerror((isotp_status_t)999));
}

static void test_extended_ids(void)
{
    ca.tx_id = cb.rx_id = 0x18DA00F1U;
    ca.rx_id = cb.tx_id = 0x18DAF100U;
    ca.extended = cb.extended = true;
    start();
    transfer_ok(0, 90, 5);
    TEST_ASSERT_TRUE(bus.trace[0].frame.extended);
    TEST_ASSERT_EQUAL_HEX32(0x18DA00F1U, bus.trace[0].frame.id);
}

/* 400 transfers with random sizes, directions, block sizes, STmin and padding. */
static void test_random_transfers_all_arrive_intact(void)
{
    uint32_t x = 12345U;
#define RND() (x ^= x << 13, x ^= x >> 17, x ^= x << 5, x)
    const uint8_t stmins[] = {0, 1, 2, 10, 0xF1, 0xF5, 0xF9};
    for (unsigned i = 0; i < 400; i++) {
        cb.block_size = (uint8_t)(RND() % 9U);
        ca.block_size = (uint8_t)(RND() % 9U);
        cb.stmin = stmins[RND() % sizeof stmins];
        ca.stmin = stmins[RND() % sizeof stmins];
        ca.pad_enabled = cb.pad_enabled = (RND() & 1U) != 0U;
        start();
        const uint16_t len = (uint16_t)(1U + RND() % 600U);
        transfer_ok(RND() & 1U, len, i);
    }
}

/* A single frame bigger than the receive buffer is refused with RX_OVERFLOW and the link stays usable. */
static void test_single_frame_larger_than_receive_buffer_is_refused(void)
{
    static uint8_t tiny[3];
    OK(isotp_init(&L, &cb, tiny, sizeof tiny));
    const uint8_t big[6] = {0x05, 1, 2, 3, 4, 5}; /* SF, 5 data bytes, buffer holds 3 */
    feed(6, big, ISOTP_ERR_RX_OVERFLOW);
    TEST_ASSERT_FALSE(isotp_rx_ready(&L));
    const uint8_t fits[4] = {0x03, 9, 8, 7};
    feed(4, fits, ISOTP_OK);
    TEST_ASSERT_TRUE(isotp_rx_ready(&L));
}

/* A first frame that arrives while the previous message is still unread is refused (RX_OVERRUN),
 * exactly like a single frame is, and the unread message is kept. */
static void test_first_frame_while_message_unread_is_an_overrun(void)
{
    link_init();
    const uint8_t sf[2] = {0x01, 0x42};
    feed(2, sf, ISOTP_OK);
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6}; /* FF announcing 20 bytes */
    feed(8, ff, ISOTP_ERR_RX_OVERRUN);
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(1, n);
    TEST_ASSERT_EQUAL_HEX8(0x42, got[0]);
}

/* A flow-control frame without its BS and STmin bytes is reported but does not abort the send:
 * the sender keeps waiting, and a proper flow-control frame still lets it continue. */
static void test_short_flow_control_frame_is_reported_and_ignored(void)
{
    link_init();
    fill(msg, 20, 7);
    OK(isotp_send(&L, msg, 20, 0));
    bool        have = false;
    can_frame_t ff   = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x10, ff.data[0] & 0xF0U);

    const uint8_t short_fc[2] = {0x30, 0x00};
    feed(2, short_fc, ISOTP_ERR_INVALID_FRAME);
    TEST_ASSERT_TRUE(isotp_tx_busy(&L));

    const uint8_t good_fc[3] = {0x30, 0x00, 0x00};
    feed(3, good_fc, ISOTP_OK);
    can_frame_t cf = poll_frame(1, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x21, cf.data[0]);
}

/* Every reserved STmin value (0x80..0xF0 and 0xFA..0xFF), including both edges of the 100..900 us
 * range, makes the sender wait the maximum, 127 ms; the neighbours 0x7F and 0xF1/0xF9 do not. */
static void test_reserved_stmin_edges_all_mean_127_ms(void)
{
    const uint8_t reserved[] = {0x80, 0xF0, 0xFA, 0xFF};
    for (size_t i = 0; i < sizeof reserved; i++) {
        link_init();
        fill(msg, 30, 1);
        OK(isotp_send(&L, msg, 30, 0));
        bool have = false;
        (void)poll_frame(0, &have);
        const uint8_t fc[3] = {0x30, 0, reserved[i]};
        feed(3, fc, ISOTP_OK);
        (void)poll_frame(0, &have);
        TEST_ASSERT_TRUE(have);
        (void)poll_frame(126, &have);
        TEST_ASSERT_FALSE(have);
        (void)poll_frame(127, &have);
        TEST_ASSERT_TRUE(have);
    }
}

/* Each argument and each configuration field is checked on its own: a single bad value is enough. */
static void test_every_null_argument_and_config_field_is_checked_alone(void)
{
    isotp_config_t c;
    isotp_link_t   l;
    uint8_t        buf[16];
    uint32_t       n = 0;

    OK(isotp_config_default(&c, 0x100, 0x200));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_init(&l, NULL, buf, sizeof buf));

    c.rx_id = 0x800; /* too big for 11 bits, tx_id fine */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    c.n_bs_ms = 0x80000000U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    c.n_cr_ms = 0;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    OK(isotp_config_default(&c, 0x100, 0x200));
    c.n_bs_ms = 0x7FFFFFFFU; /* the largest accepted values */
    c.n_cr_ms = 0x7FFFFFFFU;
    OK(isotp_init(&l, &c, buf, sizeof buf));

    TEST_ASSERT_FALSE(isotp_tx_busy(NULL));
    TEST_ASSERT_FALSE(isotp_rx_ready(NULL));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive(NULL, buf, sizeof buf, &n));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive(&l, buf, sizeof buf, NULL));
}

/* ---------------------------------------------------------------- CAN FD */
static const uint8_t fd_dls[] = {12, 16, 20, 24, 32, 48, 64};
static const uint8_t all_dls[] = {8, 12, 16, 20, 24, 32, 48, 64};
#define N_ALL_DL (sizeof all_dls / sizeof all_dls[0])

/* A frame with the FD flag, for feeding a bare link. */
static can_frame_t mkfd(uint8_t dlc, const uint8_t *d)
{
    can_frame_t f;
    memset(&f, 0, sizeof f);
    f.id  = 0x7E0;
    f.fd  = true;
    f.dlc = dlc;
    if (d != NULL) memcpy(f.data, d, dlc);
    return f;
}

static unsigned legal_len(unsigned n) /* smallest legal CAN FD frame length that holds n bytes */
{
    return can_fd_length_round_up((uint8_t)n);
}

static void test_fd_frame_capacities(void)
{
    /* SF holds dl-2 (escape header), FF holds dl-2, CF holds dl-1: worked out from the header sizes */
    for (unsigned i = 0; i < N_ALL_DL; i++) {
        const unsigned dl = all_dls[i];
        ca.tx_dl = cb.tx_dl = (uint8_t)dl;
        const unsigned sf_cap = dl == 8 ? 7 : dl - 2;
        const unsigned ff_cap = dl - 2, cf_cap = dl - 1;
        start();
        fill(msg, 4095, 3);
        /* longest single frame: one frame, no flow control */
        OK(isotp_send(&bus.node[0], msg, (uint16_t)sf_cap, bus.now));
        sim_run_until_quiet(&bus, 100);
        TEST_ASSERT_EQUAL_UINT(1, bus.n_trace);
        TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, PCI_SF));
        uint32_t n = 0;
        OK(isotp_receive(&bus.node[1], got, sizeof got, &n));
        TEST_ASSERT_EQUAL_UINT32(sf_cap, n);
        /* one byte more needs a first frame */
        start();
        OK(isotp_send(&bus.node[0], msg, (uint16_t)(sf_cap + 1U), bus.now));
        sim_run_until_quiet(&bus, 100);
        TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, PCI_FF));
        TEST_ASSERT_EQUAL_UINT(ceil_div(sf_cap + 1U - ff_cap, cf_cap), sim_count(&bus, 0, PCI_CF));
        TEST_ASSERT_EQUAL_UINT8(dl, bus.trace[0].frame.dlc); /* an FF fills the frame */
    }
}

static void test_fd_every_length_arrives_intact_for_every_frame_size(void)
{
    for (unsigned i = 0; i < N_ALL_DL; i++) {
        ca.tx_dl = cb.tx_dl = all_dls[i];
        for (unsigned pad = 0; pad < 2; pad++) {
            ca.pad_enabled = cb.pad_enabled = pad != 0;
            for (uint16_t len = 1; len <= 4095; len = (uint16_t)(len < 300 ? len + 1U : len + 37U)) {
                start();
                transfer_ok(len & 1U, len, len);
            }
            start();
            transfer_ok(0, 4095, 9);
        }
    }
}

static void test_fd_single_frame_header_and_padding(void)
{
    for (unsigned i = 0; i < sizeof fd_dls; i++) {
        ca.tx_dl = cb.tx_dl = fd_dls[i];
        for (unsigned pad = 0; pad < 2; pad++) {
            ca.pad_enabled = cb.pad_enabled = pad != 0;
            for (uint16_t len = 1; len <= (uint16_t)(fd_dls[i] - 2U); len++) {
                start();
                transfer_ok(0, len, len);
                const can_frame_t *f = &bus.trace[0].frame;
                TEST_ASSERT_TRUE(f->fd);
                if (len <= 7) {
                    TEST_ASSERT_EQUAL_HEX8(len, f->data[0]); /* classic header */
                } else {
                    TEST_ASSERT_EQUAL_HEX8(0x00, f->data[0]); /* escape header */
                    TEST_ASSERT_EQUAL_HEX8(len, f->data[1]);
                }
                const unsigned hdr   = len <= 7 ? 1U : 2U;
                unsigned       want  = legal_len(hdr + len);
                if (pad && want < 8) want = 8;
                TEST_ASSERT_EQUAL_UINT(want, f->dlc);
                for (unsigned k = hdr + len; k < f->dlc; k++) {
                    TEST_ASSERT_EQUAL_HEX8(0xCC, f->data[k]); /* padding is the configured byte */
                }
            }
        }
    }
}

static void test_fd_padding_byte_is_configurable(void)
{
    ca.tx_dl = cb.tx_dl = 16;
    ca.pad_byte         = 0x55;
    start();
    transfer_ok(0, 9, 1); /* 2 + 9 = 11 bytes -> 12-byte frame */
    TEST_ASSERT_EQUAL_UINT8(12, bus.trace[0].frame.dlc);
    TEST_ASSERT_EQUAL_HEX8(0x55, bus.trace[0].frame.data[11]);
}

static void test_fd_flow_control_frames_are_fd_frames_of_their_own_size(void)
{
    ca.tx_dl = cb.tx_dl = 64;
    start();
    transfer_ok(0, 500, 4);
    const sim_trace_t *fc = NULL;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 1U) fc = &bus.trace[i];
    }
    TEST_ASSERT_NOT_NULL(fc);
    TEST_ASSERT_TRUE(fc->frame.fd);
    TEST_ASSERT_EQUAL_UINT8(8, fc->frame.dlc); /* 3 bytes padded up to the 8-byte minimum */
    ca.pad_enabled = cb.pad_enabled = false;
    start();
    transfer_ok(0, 500, 4);
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 1U) {
            TEST_ASSERT_EQUAL_UINT8(3, bus.trace[i].frame.dlc);
        }
    }
}

static void test_fd_unpadded_last_consecutive_frame_is_rounded_to_a_legal_length(void)
{
    ca.tx_dl = cb.tx_dl = 64;
    ca.pad_enabled = cb.pad_enabled = false;
    start();
    transfer_ok(0, 62 + 63 + 20, 6); /* FF 62, one full CF 63, last CF 20 data + 1 header -> 24 */
    const sim_trace_t *last    = &bus.trace[0];
    unsigned           cf_seen = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 0U && (bus.trace[i].frame.data[0] >> 4) == PCI_CF) {
            cf_seen++;
            last = &bus.trace[i];
        }
    }
    TEST_ASSERT_EQUAL_UINT(2, cf_seen);
    TEST_ASSERT_EQUAL_UINT8(24, last->frame.dlc);
}

static void test_fd_peers_with_different_frame_sizes_interoperate(void)
{
    /* the receiver learns the sender's size from the first frame; it does not need the same setting */
    for (unsigned a = 0; a < N_ALL_DL; a++) {
        for (unsigned b = 0; b < N_ALL_DL; b++) {
            ca.tx_dl = all_dls[a];
            cb.tx_dl = all_dls[b];
            const uint16_t lens[] = {1, 7, 8, 62, 63, 64, 100, 777, 4095};
            for (unsigned i = 0; i < sizeof lens / sizeof lens[0]; i++) {
                start();
                transfer_ok(0, lens[i], i);
                start();
                transfer_ok(1, lens[i], i + 50U);
            }
        }
    }
}

static void test_fd_block_size_and_stmin_work_with_big_frames(void)
{
    ca.tx_dl = cb.tx_dl = 32;
    cb.block_size       = 3;
    cb.stmin            = 5;
    start();
    transfer_ok(0, 800, 2); /* FF 30, then 31 per CF: 25 CFs -> 9 blocks of 3 -> 9 FCs */
    TEST_ASSERT_EQUAL_UINT(25, sim_count(&bus, 0, PCI_CF));
    TEST_ASSERT_EQUAL_UINT(9, sim_count(&bus, 1, PCI_FC));
    /* STmin 5 ms: inside a block (3 CFs) consecutive CFs are at least 5 ms apart */
    unsigned idx = 0;
    uint32_t prev = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        if (bus.trace[i].from == 0U && (bus.trace[i].frame.data[0] >> 4) == PCI_CF) {
            if (idx % 3U != 0U) {
                TEST_ASSERT_TRUE(bus.trace[i].t_ms - prev >= 5U);
            }
            prev = bus.trace[i].t_ms;
            idx++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(25, idx);
}

static void test_fd_link_accepts_classic_frames_and_classic_link_accepts_fd_ones(void)
{
    ca.tx_dl = 8;
    cb.tx_dl = 64;
    start();
    transfer_ok(0, 1000, 1); /* classic sender, FD receiver */
    TEST_ASSERT_FALSE(bus.trace[0].frame.fd);
    transfer_ok(1, 1000, 2); /* FD sender, classic receiver (accepts bigger frames) */
}

static void test_fd_received_single_frame_rules(void)
{
    link_init();
    uint8_t d[64];
    memset(d, 0xAA, sizeof d);
    can_frame_t f;

    d[0] = 0x00; d[1] = 10; /* escape SF of 10 bytes in a 12-byte frame */
    f = mkfd(12, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_OK, isotp_on_frame(&L, &f, 0));
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(10, n);
    TEST_ASSERT_EQUAL_HEX8(0xAA, got[9]);

    d[1] = 62; /* the longest in a 64-byte frame */
    f    = mkfd(64, d);
    OK(isotp_on_frame(&L, &f, 0));
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(62, n);

    d[1] = 63; /* one too many for the frame */
    f    = mkfd(64, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    d[1] = 0; /* length zero */
    f    = mkfd(64, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    d[1] = 5; /* escape in a frame of 8 or less is not allowed */
    f    = mkfd(8, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    d[0] = 0x05; /* classic header in a frame longer than 8 is not allowed */
    f    = mkfd(12, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    d[0] = 0x08; /* nibble 8 never valid */
    f    = mkfd(8, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    TEST_ASSERT_FALSE(isotp_rx_ready(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, L.rx_state);
}

static void test_fd_received_first_frame_rules(void)
{
    uint8_t d[64];
    memset(d, 0x11, sizeof d);
    /* a first frame must fill its frame and carry a length that would not fit a single frame of that size */
    const struct { uint8_t dlc; uint16_t len; isotp_status_t want; } c[] = {
        {12, 10, ISOTP_ERR_INVALID_FRAME}, /* a 12-byte SF holds 10: 10 bytes must go in a SF */
        {12, 11, ISOTP_OK},
        {64, 62, ISOTP_ERR_INVALID_FRAME},
        {64, 63, ISOTP_OK},
        {64, 4095, ISOTP_OK},
        {8, 7, ISOTP_ERR_INVALID_FRAME},
        {8, 8, ISOTP_OK},
        {48, 46, ISOTP_ERR_INVALID_FRAME},
        {48, 47, ISOTP_OK},
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        link_init();
        d[0]         = (uint8_t)(0x10U | (c[i].len >> 8));
        d[1]         = (uint8_t)c[i].len;
        can_frame_t f = mkfd(c[i].dlc, d);
        f.fd         = c[i].dlc > 8;
        TEST_ASSERT_EQUAL_INT_MESSAGE(c[i].want, isotp_on_frame(&L, &f, 0), "FF case");
        TEST_ASSERT_EQUAL_INT(c[i].want == ISOTP_OK ? ISOTP_RX_RECEIVING : ISOTP_RX_IDLE, L.rx_state);
    }
    /* an FF shorter than 8 bytes, with or without the FD flag */
    link_init();
    d[0] = 0x10; d[1] = 0xFF;
    can_frame_t f = mkf(0x7E0, 6, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    /* a 12-bit length of 0 is the 32-bit escape; it may not carry a length the 12-bit field could hold */
    d[1] = 0; d[2] = 0; d[3] = 0; d[4] = 0x0F; d[5] = 0xFF; /* 4095 */
    f    = mkfd(64, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
}

static void test_fd_received_consecutive_frame_size_rules(void)
{
    uint8_t d[64];
    memset(d, 0x22, sizeof d);
    can_frame_t f;
    /* FF of 100 bytes in 32-byte frames: 30 in the FF, then CFs of 31, 31, 8 */
    d[0] = 0x10; d[1] = 100;
    f    = mkfd(32, d);
    link_init();
    OK(isotp_on_frame(&L, &f, 0));
    d[0] = 0x21;
    f    = mkfd(24, d); /* a non-final CF smaller than the FF's size: error, reception ends */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, L.rx_state);

    d[0] = 0x10; d[1] = 100;
    f    = mkfd(32, d);
    link_init();
    OK(isotp_on_frame(&L, &f, 0));
    d[0] = 0x21;
    f    = mkfd(48, d); /* larger than the FF's size: also an error */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 0));

    /* the correct sequence, with a last CF holding 8 data bytes in a short frame */
    link_init();
    d[0] = 0x10; d[1] = 100;
    f    = mkfd(32, d);
    OK(isotp_on_frame(&L, &f, 0));
    d[0] = 0x21; f = mkfd(32, d); OK(isotp_on_frame(&L, &f, 1));
    d[0] = 0x22; f = mkfd(32, d); OK(isotp_on_frame(&L, &f, 2));
    d[0] = 0x23; f = mkfd(12, d); OK(isotp_on_frame(&L, &f, 3)); /* 9 bytes needed, 12 is legal */
    TEST_ASSERT_TRUE(isotp_rx_ready(&L));
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(100, n);

    /* the last CF too short for its data */
    link_init();
    d[0] = 0x10; d[1] = 100;
    f    = mkfd(32, d);
    OK(isotp_on_frame(&L, &f, 0));
    d[0] = 0x21; f = mkfd(32, d); OK(isotp_on_frame(&L, &f, 1));
    d[0] = 0x22; f = mkfd(32, d); OK(isotp_on_frame(&L, &f, 2));
    d[0] = 0x23; f = mkfd(8, d); /* an 8-byte CAN FD frame */
    /* 1 + 8 data bytes needed (100 - 30 - 62 = 8): 8 is too short */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 3));
}

static void test_fd_flow_control_sent_by_a_receiver_of_fd_frames(void)
{
    const uint8_t d[64] = {0x10, 100};
    link_init();
    can_frame_t f = mkfd(32, d);
    OK(isotp_on_frame(&L, &f, 0));
    bool have = false;
    can_frame_t fc = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x30, fc.data[0]);
    TEST_ASSERT_FALSE(fc.fd); /* this link is configured for classic frames */
}

static void test_fd_config_validation(void)
{
    for (unsigned dl = 0; dl < 256; dl++) {
        isotp_config_t c = cb;
        c.tx_dl          = (uint8_t)dl;
        isotp_link_t l;
        uint8_t      buf[16];
        const bool   legal = dl == 8 || dl == 12 || dl == 16 || dl == 20 || dl == 24 || dl == 32 ||
                           dl == 48 || dl == 64;
        TEST_ASSERT_EQUAL_INT(legal ? ISOTP_OK : ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, buf, sizeof buf));
    }
    isotp_config_t d;
    OK(isotp_config_default(&d, 1, 2));
    TEST_ASSERT_EQUAL_UINT8(8, d.tx_dl); /* classic by default */
}

static void test_fd_ids_extended_and_fd_flag_on_every_frame(void)
{
    ca.tx_dl = cb.tx_dl = 20;
    ca.extended = cb.extended = true;
    ca.tx_id = 0x18DA00F1; ca.rx_id = 0x18DAF100;
    cb.tx_id = 0x18DAF100; cb.rx_id = 0x18DA00F1;
    start();
    transfer_ok(0, 300, 7);
    for (unsigned i = 0; i < bus.n_trace; i++) {
        TEST_ASSERT_TRUE(bus.trace[i].frame.fd);
        TEST_ASSERT_TRUE(bus.trace[i].frame.extended);
    }
}

static void test_fd_random_transfers_with_random_settings(void)
{
    uint32_t rng = 12345U;
    for (unsigned it = 0; it < 400; it++) {
        rng = rng * 1664525U + 1013904223U;
        ca.tx_dl = all_dls[(rng >> 8) % N_ALL_DL];
        cb.tx_dl = all_dls[(rng >> 12) % N_ALL_DL];
        ca.pad_enabled = (rng >> 16) & 1U;
        cb.pad_enabled = (rng >> 17) & 1U;
        cb.block_size  = (uint8_t)((rng >> 18) % 5U);
        cb.stmin       = (uint8_t)((rng >> 21) % 3U);
        start();
        transfer_ok((rng >> 23) & 1U, (uint16_t)(1U + (rng >> 4) % 4095U), it);
    }
}


/* ---------------------------------------------------------------- 32-bit length escape */
static void start_big(void)
{
    OK(sim_init(&bus, &ca, big_a, (uint32_t)sizeof big_a, &cb, big_b, (uint32_t)sizeof big_b));
}

static void test_escape_first_frame_bytes_at_the_4095_boundary(void)
{
    /* 4095 still fits the 12-bit field: 1F FF, then 6 data bytes */
    start_big();
    fill(msg, 4096, 2);
    OK(isotp_send(&bus.node[0], msg, 4095, 0));
    sim_step(&bus);
    const can_frame_t *f = &bus.trace[0].frame;
    TEST_ASSERT_EQUAL_HEX8(0x1F, f->data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, f->data[1]);
    TEST_ASSERT_EQUAL_MEMORY(msg, &f->data[2], 6);
    /* 4096 needs the escape: 10 00, length 00 00 10 00 big-endian, then 8 - 6 = 2 data bytes */
    start_big();
    OK(isotp_send(&bus.node[0], msg, 4096, 0));
    sim_step(&bus);
    const uint8_t hdr[6] = {0x10, 0x00, 0x00, 0x00, 0x10, 0x00};
    TEST_ASSERT_EQUAL_MEMORY(hdr, f->data, 6);
    TEST_ASSERT_EQUAL_MEMORY(msg, &f->data[6], 2);
    TEST_ASSERT_EQUAL_UINT8(8, f->dlc);
}

static void test_escape_transfers_for_every_frame_size(void)
{
    /* FF carries dl - 6 bytes with the escape, every CF dl - 1 */
    const uint32_t lens[] = {4096, 4097, 5000, 8191, 8192, 12345, 20000};
    for (unsigned i = 0; i < N_ALL_DL; i++) {
        const unsigned dl = all_dls[i];
        ca.tx_dl = cb.tx_dl = (uint8_t)dl;
        for (unsigned pad = 0; pad < 2; pad++) {
            ca.pad_enabled = cb.pad_enabled = pad != 0;
            for (unsigned k = 0; k < sizeof lens / sizeof lens[0]; k++) {
                start_big();
                transfer_ok(k & 1U, lens[k], k + i);
                const unsigned from = k & 1U;
                TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, from, PCI_FF));
                TEST_ASSERT_EQUAL_UINT(ceil_div(lens[k] - (dl - 6U), dl - 1U), sim_count(&bus, from, PCI_CF));
            }
        }
    }
}

static void test_escape_between_peers_with_different_frame_sizes(void)
{
    for (unsigned a = 0; a < N_ALL_DL; a++) {
        for (unsigned b = 0; b < N_ALL_DL; b++) {
            ca.tx_dl = all_dls[a];
            cb.tx_dl = all_dls[b];
            start_big();
            transfer_ok(0, 6000, a);
            start_big();
            transfer_ok(1, 6000, b + 9U);
        }
    }
}

static void test_escape_message_larger_than_the_buffer_is_refused_with_overflow(void)
{
    link_init(); /* lbuf holds 4095 bytes */
    const uint8_t ff[8] = {0x10, 0x00, 0x00, 0x00, 0x10, 0x00, 1, 2}; /* 4096 bytes */
    feed(8, ff, ISOTP_ERR_RX_OVERFLOW);
    bool        have = false;
    can_frame_t fc   = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x32, fc.data[0]); /* FC overflow */
    /* the largest 32-bit length is also just an overflow, not a crash */
    const uint8_t huge[8] = {0x10, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 1, 2};
    feed(8, huge, ISOTP_ERR_RX_OVERFLOW);
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_IDLE, L.rx_state);
}

static void test_escape_received_on_a_bare_link(void)
{
    /* a 64-byte CAN FD escape FF for 5000 bytes: 58 data bytes, then CFs of 63 */
    static uint8_t     buf[6000];
    static isotp_link_t lk;
    OK(isotp_init(&lk, &cb, buf, sizeof buf));
    uint8_t d[64];
    for (unsigned i = 0; i < 64; i++) d[i] = (uint8_t)(0x40U + i);
    d[0] = 0x10; d[1] = 0x00; d[2] = 0x00; d[3] = 0x00; d[4] = 0x13; d[5] = 0x88; /* 5000 */
    can_frame_t f = mkfd(64, d);
    OK(isotp_on_frame(&lk, &f, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, lk.rx_state);
    TEST_ASSERT_EQUAL_UINT32(5000, lk.rx_len);
    TEST_ASSERT_EQUAL_UINT32(58, lk.rx_off);
    TEST_ASSERT_EQUAL_HEX8(0x46, buf[0]); /* first data byte is frame byte 6 */
    /* an escape FF in a frame shorter than 8 bytes has no room for the length */
    OK(isotp_init(&lk, &cb, buf, sizeof buf));
    f = mkf(0x7E0, 6, d);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&lk, &f, 0));
}

static void test_receive_buffer_limits_long_messages(void)
{
    /* the receiver's buffer, not the protocol, is the limit: 20000 bytes fit a 20000-byte buffer and are refused by a 10000-byte one */
    start_big();
    transfer_ok(0, 20000, 4);
    start_big();
    fill(msg, 20000, 5);
    OK(isotp_send(&bus.node[0], msg, 20000, 0));
    static uint8_t small[10000];
    isotp_link_t   rx;
    OK(isotp_init(&rx, &cb, small, sizeof small));
    bool        have = false;
    can_frame_t f;
    OK(isotp_poll(&bus.node[0], 0, &f, &have));
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_RX_OVERFLOW, isotp_on_frame(&rx, &f, 0));
}

/* ---------------------------------------------------------------- extended and mixed addressing */
/* A is node 0x10, B is node 0x20. Extended: byte 0 of every frame is the TARGET's address, so A
 * writes 0x20 and accepts 0x10. Mixed: byte 0 is one address extension, the same both ways. */
static void use_extended(void)
{
    ca.addressing = cb.addressing = ISOTP_ADDR_EXTENDED;
    ca.tx_addr = 0x20U; ca.rx_addr = 0x10U;
    cb.tx_addr = 0x10U; cb.rx_addr = 0x20U;
}

static void use_mixed(void)
{
    ca.addressing = cb.addressing = ISOTP_ADDR_MIXED;
    ca.tx_addr = ca.rx_addr = cb.tx_addr = cb.rx_addr = 0x99U;
}

static void test_addressing_config_rules(void)
{
    isotp_link_t l;
    isotp_config_t c;
    OK(isotp_config_default(&c, 0x600U, 0x600U));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, lbuf, 10)); /* normal: ids must differ */
    c.addressing = ISOTP_ADDR_EXTENDED;
    c.tx_addr = c.rx_addr = 0x10U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, lbuf, 10)); /* same id and same byte */
    c.rx_addr = 0x20U;
    OK(isotp_init(&l, &c, lbuf, 10)); /* one id, told apart by the address byte */
    c.addressing = ISOTP_ADDR_MIXED;
    c.rx_id = 0x601U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, lbuf, 10)); /* mixed: one extension */
    c.rx_addr = 0x10U;
    OK(isotp_init(&l, &c, lbuf, 10));
    c.rx_id = 0x600U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, lbuf, 10)); /* mixed: ids must differ */
    c.rx_id = 0x601U;
    c.addressing = (isotp_addressing_t)3;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &c, lbuf, 10));
}

/* Classic frames, extended addressing: SF holds 6 bytes, FF 5, CF 6, FC is 4 bytes before padding. */
static void test_extended_addressing_classic_frame_layout(void)
{
    use_extended();
    ca.pad_enabled = cb.pad_enabled = false;
    start();
    transfer_ok(0, 6, 1);
    TEST_ASSERT_EQUAL_UINT(1, bus.n_trace);
    const can_frame_t *sf = &bus.trace[0].frame;
    TEST_ASSERT_EQUAL_UINT8(8, sf->dlc);
    TEST_ASSERT_EQUAL_HEX8(0x20, sf->data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x06, sf->data[1]);
    TEST_ASSERT_EQUAL_MEMORY(msg, &sf->data[2], 6);

    start();
    transfer_ok(0, 7, 2); /* one byte too many for a SF: FF (5 bytes) + one CF (2 bytes) */
    TEST_ASSERT_EQUAL_UINT(3, bus.n_trace);
    const can_frame_t *ff = &bus.trace[0].frame, *fc = &bus.trace[1].frame, *cf = &bus.trace[2].frame;
    const uint8_t ff_want[8] = {0x20, 0x10, 0x07, msg[0], msg[1], msg[2], msg[3], msg[4]};
    TEST_ASSERT_EQUAL_UINT8(8, ff->dlc);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(ff_want, ff->data, 8);
    const uint8_t fc_want[4] = {0x10, 0x30, 0x00, 0x00}; /* from B, addressed to A */
    TEST_ASSERT_EQUAL_UINT(1, bus.trace[1].from);
    TEST_ASSERT_EQUAL_UINT8(4, fc->dlc);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(fc_want, fc->data, 4);
    const uint8_t cf_want[4] = {0x20, 0x21, msg[5], msg[6]};
    TEST_ASSERT_EQUAL_UINT8(4, cf->dlc);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(cf_want, cf->data, 4);
}

/* CAN FD, 12-byte frames, mixed addressing: up to 6 bytes keep the 1-byte SF header, 7..9 use the
 * 2-byte escape header, 10 needs a FF (12 - 1 - 2 = 9 data bytes) + one CF. */
static void test_mixed_addressing_can_fd_single_frame_edges(void)
{
    use_mixed();
    ca.tx_dl = cb.tx_dl = 12U;
    ca.pad_enabled = cb.pad_enabled = false;
    const uint8_t hdr_len[] = {1, 1, 1, 1, 1, 1, 2, 2, 2}; /* length 1..9 */
    for (uint8_t len = 1; len <= 9; len++) {
        start();
        transfer_ok(0, len, len);
        TEST_ASSERT_EQUAL_UINT(1, bus.n_trace);
        const can_frame_t *f = &bus.trace[0].frame;
        TEST_ASSERT_EQUAL_HEX8(0x99, f->data[0]);
        if (hdr_len[len - 1U] == 1U) {
            TEST_ASSERT_EQUAL_HEX8(len, f->data[1]);
            TEST_ASSERT_EQUAL_UINT8(2U + len, f->dlc);
        } else {
            TEST_ASSERT_EQUAL_HEX8(0x00, f->data[1]);
            TEST_ASSERT_EQUAL_HEX8(len, f->data[2]);
            TEST_ASSERT_EQUAL_UINT8(12, f->dlc); /* 3 + len (10..12) rounded up to the legal 12 */
        }
    }
    start();
    transfer_ok(0, 10, 3);
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, PCI_FF));
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, PCI_CF));
}

/* Every length 1..300 plus long ones, both modes, classic and 64-byte frames; frame counts follow
 * from the capacities with one address byte: SF 7-1 (FD: dl-3), FF dl-3, CF dl-2. */
static void test_addressed_transfers_all_lengths(void)
{
    const uint8_t dls[2] = {8, 64};
    for (unsigned m = 0; m < 2; m++) {
        for (unsigned k = 0; k < 2; k++) {
            setUp();
            if (m == 0) use_extended(); else use_mixed();
            ca.tx_dl = cb.tx_dl = dls[k];
            const unsigned dl = dls[k], sf_max = (dl == 8U) ? 6U : dl - 3U;
            for (uint32_t len = 1; len <= 300; len++) {
                start();
                transfer_ok(len & 1U, len, len);
                const unsigned from = len & 1U;
                if (len <= sf_max) {
                    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, from, PCI_SF));
                    TEST_ASSERT_EQUAL_UINT(0, sim_count(&bus, from, PCI_FF));
                } else {
                    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, from, PCI_FF));
                    TEST_ASSERT_EQUAL_UINT(ceil_div(len - (dl - 3U), dl - 2U), sim_count(&bus, from, PCI_CF));
                }
            }
            const uint32_t longs[3] = {4095, 4096, 9000}; /* 4096 and up: 32-bit length escape, FF dl-7 */
            for (unsigned i = 0; i < 3; i++) {
                start_big();
                transfer_ok(i & 1U, longs[i], i);
                const unsigned ff = (longs[i] > 4095U) ? dl - 7U : dl - 3U;
                TEST_ASSERT_EQUAL_UINT(ceil_div(longs[i] - ff, dl - 2U), sim_count(&bus, i & 1U, PCI_CF));
            }
        }
    }
}

/* Two links on ONE CAN id, told apart only by the address byte. */
static void test_extended_addressing_shares_one_can_id(void)
{
    use_extended();
    ca.tx_id = ca.rx_id = cb.tx_id = cb.rx_id = 0x600U;
    start();
    transfer_ok(0, 100, 1);
    transfer_ok(1, 50, 2);
    /* A frame A itself sent (byte 0x20) is not for A (it accepts 0x10). */
    isotp_link_t a;
    OK(isotp_init(&a, &ca, lbuf, sizeof lbuf));
    const uint8_t own[8] = {0x20, 0x03, 1, 2, 3, 0xCC, 0xCC, 0xCC};
    const can_frame_t f = mkf(0x600, 8, own);
    OK(isotp_on_frame(&a, &f, 0));
    TEST_ASSERT_FALSE(isotp_rx_ready(&a));
}

static void feed_addr(isotp_link_t *l, uint8_t dlc, const uint8_t *d, isotp_status_t want)
{
    const can_frame_t f = mkf(0x7E0, dlc, d);
    TEST_ASSERT_EQUAL_INT(want, isotp_on_frame(l, &f, 0));
}

/* Bare link B (accepts 0x20): frames with another address byte are ignored, even mid-message. */
static void test_extended_addressing_filters_on_the_address_byte(void)
{
    use_extended();
    isotp_link_t b;
    OK(isotp_init(&b, &cb, lbuf, sizeof lbuf));
    const uint8_t other_sf[8] = {0x21, 0x03, 1, 2, 3, 0, 0, 0};
    feed_addr(&b, 8, other_sf, ISOTP_OK);
    feed_addr(&b, 0, other_sf, ISOTP_OK); /* no address byte at all: cannot be for us */
    TEST_ASSERT_FALSE(isotp_rx_ready(&b));
    const uint8_t only_addr[1] = {0x20};
    feed_addr(&b, 1, only_addr, ISOTP_ERR_INVALID_FRAME); /* ours, but no PCI byte */
    const uint8_t bad_ff[8] = {0x20, 0x10, 0x06, 1, 2, 3, 4, 5}; /* 6 bytes fit an addressed SF */
    feed_addr(&b, 8, bad_ff, ISOTP_ERR_INVALID_FRAME);

    const uint8_t ff[8] = {0x20, 0x10, 0x0B, 1, 2, 3, 4, 5}; /* 11 bytes: FF 5 + CF 6 */
    feed_addr(&b, 8, ff, ISOTP_OK);
    const uint8_t foreign_cf[8] = {0x30, 0x25, 9, 9, 9, 9, 9, 9}; /* wrong SN too: must not abort */
    feed_addr(&b, 8, foreign_cf, ISOTP_OK);
    const uint8_t cf[8] = {0x20, 0x21, 6, 7, 8, 9, 10, 11};
    feed_addr(&b, 8, cf, ISOTP_OK);
    uint32_t n = 0;
    OK(isotp_receive(&b, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(11, n);
    for (uint8_t i = 0; i < 11; i++) {
        TEST_ASSERT_EQUAL_UINT8(i + 1U, got[i]);
    }
}

/* ---------------------------------------------------------------- CAN FD bit-rate switch */
static void test_brs_config_rule(void)
{
    isotp_link_t l;
    cb.brs = true; /* tx_dl is still 8: a classic frame cannot switch bit rate */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.tx_dl = 12U;
    OK(isotp_init(&l, &cb, lbuf, 10));
}

/* Both links CAN FD with BRS: every frame on the bus, flow control included, carries fd and brs. */
static void test_brs_on_every_frame_both_directions(void)
{
    ca.tx_dl = cb.tx_dl = 64U;
    ca.brs = cb.brs = true;
    cb.block_size = 2U; /* several FC frames */
    start();
    transfer_ok(0, 1000, 1);
    TEST_ASSERT_TRUE(sim_count(&bus, 1, PCI_FC) > 1U);
    for (unsigned i = 0; i < bus.n_trace; i++) {
        TEST_ASSERT_TRUE(bus.trace[i].frame.fd);
        TEST_ASSERT_TRUE(bus.trace[i].frame.brs);
    }
    transfer_ok(1, 5, 2); /* a short single frame too */
}

/* Only A switches bit rate; B sends classic frames. Each side's frames follow its own setting, and the
 * receivers accept the other's format. */
static void test_brs_sender_with_classic_peer(void)
{
    ca.tx_dl = 32U;
    ca.brs   = true;
    start();
    transfer_ok(0, 300, 3);
    transfer_ok(1, 300, 4);
    unsigned a_frames = 0;
    for (unsigned i = 0; i < bus.n_trace; i++) {
        const can_frame_t *f = &bus.trace[i].frame;
        if (bus.trace[i].from == 0U) {
            a_frames++;
            TEST_ASSERT_TRUE(f->fd && f->brs);
        } else {
            TEST_ASSERT_FALSE(f->fd || f->brs);
        }
    }
    TEST_ASSERT_TRUE(a_frames > 2U);
}

/* ---------------------------------------------------------------- transmit confirmation, N_As / N_Ar */
static void test_tx_confirm_config_rules(void)
{
    isotp_link_t l;
    TEST_ASSERT_EQUAL_UINT32(1000, cb.n_as_ms);
    TEST_ASSERT_EQUAL_UINT32(1000, cb.n_ar_ms);
    cb.n_as_ms = 0U; /* ignored while tx_confirm is off */
    OK(isotp_init(&l, &cb, lbuf, 10));
    cb.tx_confirm = true;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.n_as_ms = 1000U;
    cb.n_ar_ms = 0x80000000U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.n_ar_ms = 0U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.n_as_ms = 0x80000000U;
    cb.n_ar_ms = 1000U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.n_as_ms = 1000U;
    cb.n_ar_ms = 0x7FFFFFFFU;
    OK(isotp_init(&l, &cb, lbuf, 10));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_tx_confirm(NULL, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NOT_PENDING, isotp_tx_confirm(&l, 0)); /* nothing sent yet */
}

/* With confirmations (on the next tick, or 3 ms later) every transfer still works, both ways. */
static void test_tx_confirm_transfers(void)
{
    const uint32_t delays[2] = {0, 3};
    for (unsigned d = 0; d < 2; d++) {
        for (uint32_t len = 1; len <= 300; len += (len < 20U) ? 1U : 37U) {
            setUp();
            ca.tx_confirm = cb.tx_confirm = true;
            cb.block_size = ca.block_size = 2U;
            start();
            bus.confirm_delay[0] = bus.confirm_delay[1] = delays[d];
            transfer_ok(len & 1U, len, len);
        }
    }
}

/* Only one frame in flight; a single frame keeps the sender busy until it is confirmed. */
static void test_tx_confirm_one_frame_in_flight(void)
{
    cb.tx_confirm = true;
    link_init();
    fill(msg, 3, 1);
    OK(isotp_send(&L, msg, 3, 0));
    bool have = false;
    (void)poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_TRUE(isotp_tx_busy(&L)); /* SF handed out, not yet on the bus */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_BUSY, isotp_send(&L, msg, 3, 0));
    OK(isotp_tx_confirm(&L, 2));
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NOT_PENDING, isotp_tx_confirm(&L, 3)); /* confirmed once only */

    fill(msg, 20, 2);
    OK(isotp_send(&L, msg, 20, 10));
    (void)poll_frame(10, &have); /* FF */
    TEST_ASSERT_TRUE(have);
    const uint8_t cts[3] = {0x30, 0, 0};
    feed(3, cts, ISOTP_OK); /* even with the FC already here, the next CF waits for the FF's confirmation */
    (void)poll_frame(11, &have);
    TEST_ASSERT_FALSE(have);
    OK(isotp_tx_confirm(&L, 12));
    const can_frame_t cf = poll_frame(12, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x21, cf.data[0]);
}

/* N_As: a data frame never confirmed aborts the send exactly n_as_ms after it was handed out. */
static void test_tx_confirm_n_as_timeout(void)
{
    cb.tx_confirm = true;
    cb.n_as_ms    = 50U;
    link_init();
    fill(msg, 20, 3);
    OK(isotp_send(&L, msg, 20, 0));
    bool have = false;
    (void)poll_frame(100, &have); /* FF at t = 100 */
    TEST_ASSERT_TRUE(have);
    can_frame_t f;
    OK(isotp_poll(&L, 149, &f, &have));
    TEST_ASSERT_FALSE(have);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_AS, isotp_poll(&L, 150, &f, &have));
    TEST_ASSERT_FALSE(isotp_tx_busy(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NOT_PENDING, isotp_tx_confirm(&L, 151)); /* too late */
    OK(isotp_send(&L, msg, 20, 151)); /* the link is usable again */
}

/* N_Ar: our flow control frame never confirmed aborts the reception after n_ar_ms. */
static void test_tx_confirm_n_ar_timeout(void)
{
    cb.tx_confirm = true;
    cb.n_ar_ms    = 30U;
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    feed(8, ff, ISOTP_OK);
    bool have = false;
    const can_frame_t fc = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x30, fc.data[0]);
    can_frame_t f;
    OK(isotp_poll(&L, 29, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_AR, isotp_poll(&L, 30, &f, &have));
    const uint8_t cf[8] = {0x21, 7, 8, 9, 10, 11, 12, 13};
    feed(8, cf, ISOTP_OK); /* stray now: ignored */
    TEST_ASSERT_FALSE(isotp_rx_ready(&L));

    /* an overflow FC (no reception follows it) is confirmed like any other frame */
    OK(isotp_init(&L, &cb, lbuf, 10)); /* 10-byte buffer, the FF announces 20 */
    feed(8, ff, ISOTP_ERR_RX_OVERFLOW);
    const can_frame_t ovf = poll_frame(40, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x32, ovf.data[0]);
    OK(isotp_tx_confirm(&L, 41));
    OK(isotp_poll(&L, 1000, &f, &have)); /* nothing left to time out */
    TEST_ASSERT_FALSE(have);
}

/* N_Bs, N_Cr and STmin count from the confirmation, not from when the frame was handed out. */
static void test_tx_confirm_timers_start_at_confirmation(void)
{
    can_frame_t f;
    bool have = false;
    /* N_Bs: FF handed out at 0, confirmed at 900; n_bs 1000 -> times out at 1900, not 1000 */
    cb.tx_confirm = true;
    link_init();
    fill(msg, 20, 4);
    OK(isotp_send(&L, msg, 20, 0));
    (void)poll_frame(0, &have);
    OK(isotp_tx_confirm(&L, 900));
    OK(isotp_poll(&L, 1899, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_BS, isotp_poll(&L, 1900, &f, &have));

    /* N_Cr: FC handed out at 0, confirmed at 500; n_cr 1000 -> times out at 1500 */
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    feed(8, ff, ISOTP_OK);
    (void)poll_frame(0, &have);
    OK(isotp_tx_confirm(&L, 500));
    OK(isotp_poll(&L, 1499, &f, &have));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_TIMEOUT_CR, isotp_poll(&L, 1500, &f, &have));

    /* STmin 10 ms: CF1 handed out at 0, confirmed at 5 -> CF2 at 15, not 10 */
    link_init();
    fill(msg, 30, 5);
    OK(isotp_send(&L, msg, 30, 0));
    (void)poll_frame(0, &have);
    OK(isotp_tx_confirm(&L, 0));
    const uint8_t cts[3] = {0x30, 0, 10};
    feed(3, cts, ISOTP_OK);
    (void)poll_frame(0, &have); /* CF1 */
    TEST_ASSERT_TRUE(have);
    OK(isotp_tx_confirm(&L, 5));
    (void)poll_frame(14, &have);
    TEST_ASSERT_FALSE(have);
    (void)poll_frame(15, &have);
    TEST_ASSERT_TRUE(have);
}

/* On the simulated bus: node A's controller never sends (no confirmation); A reports N_As, B sees nothing. */
static void test_tx_confirm_lost_frame_on_the_bus(void)
{
    ca.tx_confirm = true;
    ca.n_as_ms    = 40U;
    start();
    bus.confirm_delay[0] = SIM_NO_CONFIRM;
    fill(msg, 100, 6);
    OK(isotp_send(&bus.node[0], msg, 100, bus.now));
    const uint32_t used = sim_run_until_quiet(&bus, 1000U);
    TEST_ASSERT_TRUE(sim_has_err(&bus, 0, ISOTP_ERR_TIMEOUT_AS));
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[1]);
    TEST_ASSERT_EQUAL_UINT32(41, used); /* the FF at tick 0, the timeout on the poll at tick 40 */
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));
}

/* ---------------------------------------------------------------- full duplex, N_Br / N_Cs */
/* One link sends and receives at the same time: both nodes send a long message, starting on the same tick
 * or one of them starting while it is already receiving. */
static void test_full_duplex_both_nodes_send_at_once(void)
{
    static uint8_t m0[3000], m1[3000], g[3000];
    const uint8_t  dls[2] = {8, 64}, bss[2] = {0, 3};
    for (unsigned k = 0; k < 4; k++) {
        setUp();
        ca.tx_dl = cb.tx_dl = dls[k & 1U];
        ca.block_size = cb.block_size = bss[k >> 1];
        ca.stmin = cb.stmin = (uint8_t)(k >> 1);
        start();
        fill(m0, sizeof m0, 1);
        fill(m1, sizeof m1, 2);
        OK(isotp_send(&bus.node[0], m0, sizeof m0, bus.now));
        if (k >= 2U) { /* the other node starts its own send in the middle of receiving */
            sim_run(&bus, 10U);
            TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, bus.node[1].rx_state);
        }
        OK(isotp_send(&bus.node[1], m1, sizeof m1, bus.now));
        sim_run_until_quiet(&bus, 20000U);
        TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
        /* each node sent data frames AND flow control frames: both directions really overlapped */
        TEST_ASSERT_TRUE(sim_count(&bus, 0, PCI_FC) >= 1U && sim_count(&bus, 1, PCI_FC) >= 1U);
        uint32_t n = 0;
        OK(isotp_receive(&bus.node[1], g, sizeof g, &n));
        TEST_ASSERT_EQUAL_UINT32(sizeof m0, n);
        TEST_ASSERT_EQUAL_MEMORY(m0, g, sizeof m0);
        OK(isotp_receive(&bus.node[0], g, sizeof g, &n));
        TEST_ASSERT_EQUAL_UINT32(sizeof m1, n);
        TEST_ASSERT_EQUAL_MEMORY(m1, g, sizeof m1);
    }
}

/* N_Br: the receiver's flow control goes out on the first poll after the first frame (or after the last
 * frame of a block). N_Cs: the sender's next CF goes out on the first poll its STmin allows. */
static void test_flow_control_and_consecutive_frames_are_not_delayed(void)
{
    bool have = false;
    link_init(); /* L receives */
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    feed(8, ff, ISOTP_OK);
    const can_frame_t fc = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0x30, fc.data[0]);

    link_init(); /* L sends 30 bytes: FF + 4 CFs, peer asks for STmin 5 ms */
    fill(msg, 30, 7);
    OK(isotp_send(&L, msg, 30, 0));
    (void)poll_frame(0, &have);
    const uint8_t cts[3] = {0x30, 0, 5};
    feed(3, cts, ISOTP_OK);
    uint32_t t_cf[4], n_cf = 0;
    for (uint32_t t = 0; t < 100U && n_cf < 4U; t++) {
        (void)poll_frame(t, &have);
        if (have) {
            t_cf[n_cf++] = t;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(4, n_cf);
    TEST_ASSERT_EQUAL_UINT32(0, t_cf[0]); /* right away */
    for (unsigned i = 1; i < 4; i++) {
        TEST_ASSERT_EQUAL_UINT32(t_cf[i - 1] + 5U, t_cf[i]); /* exactly STmin apart, no extra delay */
    }
}

/* ---------------------------------------------------------------- functional addressing, format separation */
static void test_functional_config_rules(void)
{
    isotp_link_t l;
    cb.func_rx    = true;
    cb.func_rx_id = 0x7E0U; /* same as the physical rx id: ambiguous */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.func_rx_id = 0x800U; /* not an 11-bit id */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.func_rx_id = 0x7DFU;
    OK(isotp_init(&l, &cb, lbuf, 10));
    cb.func_tx    = true;
    cb.func_tx_id = 0x800U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.func_tx_id = 0x7E8U; /* the physical tx id may double as the functional one */
    OK(isotp_init(&l, &cb, lbuf, 10));
    /* with mixed addressing the functional id must still differ from the physical one */
    cb.addressing = ISOTP_ADDR_MIXED;
    cb.tx_addr = cb.rx_addr = 0x99U;
    cb.func_rx_id = cb.rx_id;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.func_rx_id = 0x7DFU;
    OK(isotp_init(&l, &cb, lbuf, 10));
    /* extended addressing may share the id, if the functional address differs from our own */
    cb.addressing = ISOTP_ADDR_EXTENDED;
    cb.tx_addr = 0x10U; cb.rx_addr = 0x20U;
    cb.func_rx_id = cb.rx_id;
    cb.func_rx_addr = 0x20U;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_init(&l, &cb, lbuf, 10));
    cb.func_rx_addr = 0xFFU;
    OK(isotp_init(&l, &cb, lbuf, 10));
}

/* Functional sends are single frames on func_tx_id; longer messages are refused. */
static void test_functional_send_single_frames_only(void)
{
    link_init();
    fill(msg, 62, 1);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_CONFIG, isotp_send_functional(&L, msg, 2, 0)); /* not enabled */
    cb.func_tx    = true;
    cb.func_tx_id = 0x7DFU;
    link_init();
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_send_functional(&L, NULL, 2, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_send_functional(NULL, msg, 2, 0));
    uint32_t n = 0;
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive_functional(NULL, got, 1, &n));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive_functional(&L, NULL, 1, &n));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NULL_ARG, isotp_receive_functional(&L, got, 1, NULL));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(NULL));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&L, msg, 0, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&L, msg, 8, 0));
    OK(isotp_send_functional(&L, msg, 7, 0));
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_BUSY, isotp_send_functional(&L, msg, 7, 0));
    bool have = false;
    const can_frame_t f = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX32(0x7DF, f.id);
    TEST_ASSERT_EQUAL_HEX8(0x07, f.data[0]);
    TEST_ASSERT_EQUAL_MEMORY(msg, &f.data[1], 7);
    OK(isotp_send(&L, msg, 3, 1)); /* the next physical message goes back to tx_id */
    TEST_ASSERT_EQUAL_HEX32(0x7E8, poll_frame(1, &have).id);

    cb.tx_dl = 64U; /* CAN FD: up to 62 bytes */
    link_init();
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&L, msg, 63, 0));
    OK(isotp_send_functional(&L, msg, 62, 0));
    const can_frame_t g = poll_frame(0, &have);
    TEST_ASSERT_EQUAL_HEX32(0x7DF, g.id);
    TEST_ASSERT_EQUAL_UINT8(64, g.dlc);
    TEST_ASSERT_EQUAL_HEX8(0x00, g.data[0]);
    TEST_ASSERT_EQUAL_HEX8(62, g.data[1]);
}

static can_frame_t func_frame(uint8_t dlc, const uint8_t *d)
{
    can_frame_t f = mkf(0x7DF, dlc, d);
    return f;
}

/* A functional request arriving in the middle of a physical download is delivered separately, and the
 * download goes on. Only single frames exist on the functional id. */
static void test_functional_request_during_a_physical_transfer(void)
{
    cb.func_rx    = true;
    cb.func_rx_id = 0x7DFU;
    link_init();
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6}; /* physical, 20 bytes */
    feed(8, ff, ISOTP_OK);
    const uint8_t tp[3] = {0x02, 0x3E, 0x80}; /* functional "tester present" */
    can_frame_t   f     = func_frame(3, tp);
    OK(isotp_on_frame(&L, &f, 1));
    TEST_ASSERT_TRUE(isotp_func_rx_ready(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, L.rx_state); /* the download is untouched */
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_RX_OVERRUN, isotp_on_frame(&L, &f, 1)); /* not read yet */
    uint32_t n = 0;
    uint8_t  small[1];
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_receive_functional(&L, small, 1, &n));
    OK(isotp_receive_functional(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(2, n);
    TEST_ASSERT_EQUAL_HEX8(0x3E, got[0]);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_NO_MESSAGE, isotp_receive_functional(&L, got, sizeof got, &n));

    const uint8_t fff[8] = {0x10, 0x20, 1, 2, 3, 4, 5, 6}; /* a functional FF: ignored */
    f = func_frame(8, fff);
    OK(isotp_on_frame(&L, &f, 2));
    const uint8_t bad[2] = {0x05, 0x01}; /* functional SF announcing 5 bytes in a 2-byte frame */
    f = func_frame(2, bad);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 2));
    f = func_frame(0, bad);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 2));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(&L));

    const uint8_t cf1[8] = {0x21, 7, 8, 9, 10, 11, 12, 13}, cf2[8] = {0x22, 14, 15, 16, 17, 18, 19, 20};
    feed(8, cf1, ISOTP_OK);
    feed(8, cf2, ISOTP_OK);
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(20, n);
    TEST_ASSERT_EQUAL_UINT8(20, got[19]);
}

/* Tester and ECU on the simulated bus: functional request one way, physical answer the other. */
static void test_functional_request_on_the_bus(void)
{
    ca.func_tx    = true;
    ca.func_tx_id = 0x7DFU;
    cb.func_rx    = true;
    cb.func_rx_id = 0x7DFU;
    start();
    const uint8_t req[2] = {0x3E, 0x00};
    OK(isotp_send_functional(&bus.node[0], req, 2, bus.now));
    sim_run_until_quiet(&bus, 100U);
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
    TEST_ASSERT_TRUE(isotp_func_rx_ready(&bus.node[1]));
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));
    transfer_ok(1, 100, 9); /* the physical channel works as before */
}

/* While a CAN FD message is arriving, classic frames neither end it nor join it (and the other way round). */
static void test_classic_and_fd_frames_do_not_mix_in_one_message(void)
{
    uint8_t d[64] = {0x10, 100};
    link_init();
    can_frame_t f = mkfd(32, d); /* CAN FD first frame, 100 bytes */
    OK(isotp_on_frame(&L, &f, 0));
    const uint8_t sf[4] = {0x03, 1, 2, 3};
    feed(4, sf, ISOTP_OK);                    /* classic SF: ignored, does not replace the message */
    const uint8_t ff[8] = {0x10, 0x14, 1, 2, 3, 4, 5, 6};
    feed(8, ff, ISOTP_OK);                    /* classic FF: ignored */
    const uint8_t cf[8] = {0x21, 9, 9, 9, 9, 9, 9, 9};
    feed(8, cf, ISOTP_OK);                    /* classic CF with the right SN: ignored, not joined */
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, L.rx_state);
    for (uint8_t i = 1; i <= 3; i++) {
        memset(d, 0x40 + i, sizeof d);
        d[0] = (uint8_t)(0x20 + i);
        f    = mkfd(32, d);
        OK(isotp_on_frame(&L, &f, i));
    }
    uint32_t n = 0;
    OK(isotp_receive(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(100, n);
    TEST_ASSERT_EQUAL_UINT8(0x41, got[30]); /* first CF data, not the classic CF's 9s */

    /* the other way round: a classic message is not ended by a CAN FD single frame */
    link_init();
    feed(8, ff, ISOTP_OK);
    d[0] = 0x05;
    f    = mkfd(8, d);
    OK(isotp_on_frame(&L, &f, 1));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, L.rx_state);
    /* with nothing in progress, either format is accepted as before */
    link_init();
    OK(isotp_on_frame(&L, &f, 1));
    TEST_ASSERT_TRUE(isotp_rx_ready(&L));
}

/* ---------------------------------------------------------------- functional + extended / mixed addressing */
/* Mixed: the same extension byte, the functional message on its own id; one byte less per frame. */
static void test_functional_with_mixed_addressing(void)
{
    ca.addressing = cb.addressing = ISOTP_ADDR_MIXED;
    ca.tx_addr = ca.rx_addr = cb.tx_addr = cb.rx_addr = 0x99U;
    ca.func_tx = true;  ca.func_tx_id = 0x7DFU;
    cb.func_rx = true;  cb.func_rx_id = 0x7DFU;
    ca.pad_enabled = cb.pad_enabled = false;
    start();
    const uint8_t req[6] = {1, 2, 3, 4, 5, 6};
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&bus.node[0], req, 7, 0)); /* 6 fit */
    OK(isotp_send_functional(&bus.node[0], req, 6, bus.now));
    sim_run_until_quiet(&bus, 100U);
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
    const can_frame_t *f = &bus.trace[0].frame;
    TEST_ASSERT_EQUAL_HEX32(0x7DF, f->id);
    const uint8_t want[8] = {0x99, 0x06, 1, 2, 3, 4, 5, 6};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, f->data, 8);
    uint32_t n = 0;
    OK(isotp_receive_functional(&bus.node[1], got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(6, n);
    TEST_ASSERT_EQUAL_MEMORY(req, got, 6);
    TEST_ASSERT_FALSE(isotp_rx_ready(&bus.node[1]));
    /* a functional frame whose extension byte is wrong is not ours */
    isotp_link_t l;
    OK(isotp_init(&l, &cb, lbuf, sizeof lbuf));
    const uint8_t other[8] = {0x98, 0x02, 7, 8, 0, 0, 0, 0};
    can_frame_t g = mkf(0x7DF, 8, other);
    OK(isotp_on_frame(&l, &g, 0));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(&l));
    g = mkf(0x7DF, 0, other); /* an empty frame carries no extension byte: not ours */
    OK(isotp_on_frame(&l, &g, 0));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(&l));
    transfer_ok(1, 100, 5); /* physical transfers still work, flow control on the physical id */
}

/* Extended: functional messages carry their own target address, here on the SAME CAN id as physical
 * traffic; the address byte tells them apart, also while a physical download is in progress. */
static void test_functional_with_extended_addressing_on_a_shared_id(void)
{
    cb.addressing = ISOTP_ADDR_EXTENDED;
    cb.tx_addr = 0x10U; cb.rx_addr = 0x20U; /* we are node 0x20 */
    cb.tx_id = 0x600U; cb.rx_id = 0x600U;
    cb.func_rx = true; cb.func_rx_id = 0x600U; cb.func_rx_addr = 0xFFU; /* "all nodes" */
    link_init();
    const uint8_t ff[8] = {0x20, 0x10, 0x14, 1, 2, 3, 4, 5}; /* physical: 20 bytes, FF holds 5 */
    can_frame_t   f = mkf(0x600, 8, ff);
    OK(isotp_on_frame(&L, &f, 0));
    const uint8_t fn[4] = {0xFF, 0x02, 0x3E, 0x80}; /* functional tester present */
    f = mkf(0x600, 4, fn);
    OK(isotp_on_frame(&L, &f, 1));
    TEST_ASSERT_TRUE(isotp_func_rx_ready(&L));
    TEST_ASSERT_EQUAL_INT(ISOTP_RX_RECEIVING, L.rx_state); /* the download is untouched */
    uint32_t n = 0;
    OK(isotp_receive_functional(&L, got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(2, n);
    TEST_ASSERT_EQUAL_HEX8(0x3E, got[0]);
    const uint8_t no[4] = {0x30, 0x02, 0x3E, 0x80}; /* another node's address: ignored */
    f = mkf(0x600, 4, no);
    OK(isotp_on_frame(&L, &f, 2));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(&L));
    const uint8_t sf6[8] = {0xFF, 0x07, 1, 2, 3, 4, 5, 6}; /* 7 bytes do not fit with an address byte */
    f = mkf(0x600, 8, sf6);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 2));
    const uint8_t only[1] = {0xFF};
    f = mkf(0x600, 1, only);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_FRAME, isotp_on_frame(&L, &f, 2));
    f = mkf(0x600, 0, only); /* empty: no address byte, so neither functional nor ours */
    OK(isotp_on_frame(&L, &f, 2));
    TEST_ASSERT_FALSE(isotp_func_rx_ready(&L));

    /* sending: byte 0 is the functional target address, and 6 bytes fit on classic CAN */
    cb.func_tx = true; cb.func_tx_id = 0x600U; cb.func_tx_addr = 0xFFU;
    link_init();
    fill(msg, 6, 3);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&L, msg, 7, 0));
    OK(isotp_send_functional(&L, msg, 6, 0));
    bool have = false;
    const can_frame_t out = poll_frame(0, &have);
    TEST_ASSERT_TRUE(have);
    TEST_ASSERT_EQUAL_HEX8(0xFF, out.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x06, out.data[1]);
    OK(isotp_send(&L, msg, 3, 1)); /* physical again: byte 0 is tx_addr */
    TEST_ASSERT_EQUAL_HEX8(0x10, poll_frame(1, &have).data[0]);
}

/* CAN FD frames with an address byte: functional single frames up to dl - 3 bytes. */
static void test_functional_with_addressing_on_can_fd(void)
{
    ca.addressing = cb.addressing = ISOTP_ADDR_MIXED;
    ca.tx_addr = ca.rx_addr = cb.tx_addr = cb.rx_addr = 0x99U;
    ca.tx_dl = cb.tx_dl = 64U;
    ca.func_tx = true; ca.func_tx_id = 0x7DFU;
    cb.func_rx = true; cb.func_rx_id = 0x7DFU;
    start();
    fill(msg, 62, 4);
    TEST_ASSERT_EQUAL_INT(ISOTP_ERR_INVALID_LENGTH, isotp_send_functional(&bus.node[0], msg, 62, 0)); /* 61 fit */
    OK(isotp_send_functional(&bus.node[0], msg, 61, bus.now));
    sim_run_until_quiet(&bus, 100U);
    uint32_t n = 0;
    OK(isotp_receive_functional(&bus.node[1], got, sizeof got, &n));
    TEST_ASSERT_EQUAL_UINT32(61, n);
    TEST_ASSERT_EQUAL_MEMORY(msg, got, 61);
    const can_frame_t *f = &bus.trace[0].frame;
    TEST_ASSERT_EQUAL_HEX8(0x99, f->data[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, f->data[1]);
    TEST_ASSERT_EQUAL_HEX8(61, f->data[2]);
    TEST_ASSERT_EQUAL_UINT8(64, f->dlc);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_single_frame_all_lengths_padded_and_unpadded);
    RUN_TEST(test_multi_frame_all_lengths_8_to_300);
    RUN_TEST(test_multi_frame_large_lengths_up_to_4095);
    RUN_TEST(test_ff_length_field_encoding);
    RUN_TEST(test_sequence_numbers_wrap_after_15);
    RUN_TEST(test_unpadded_multi_frame_last_cf_is_short);
    RUN_TEST(test_block_size_controls_number_of_flow_control_frames);
    RUN_TEST(test_flow_control_frame_contents);
    RUN_TEST(test_stmin_is_respected);
    RUN_TEST(test_full_duplex_both_directions_at_once);
    RUN_TEST(test_back_to_back_messages);
    RUN_TEST(test_timestamps_wrap_around_32_bit);
    RUN_TEST(test_timeout_waiting_for_flow_control);
    RUN_TEST(test_timeout_waiting_for_consecutive_frame);
    RUN_TEST(test_lost_consecutive_frame_aborts_reception);
    RUN_TEST(test_receiver_overflow_is_reported_to_sender);
    RUN_TEST(test_flow_control_wait_frames_then_clear_to_send);
    RUN_TEST(test_wait_frames_restart_the_timer);
    RUN_TEST(test_too_many_wait_frames);
    RUN_TEST(test_wait_frame_limit_holds_at_the_8_bit_maximum);
    RUN_TEST(test_reserved_flow_status_aborts_send);
    RUN_TEST(test_reserved_stmin_is_treated_as_127_ms);
    RUN_TEST(test_unexpected_frames_are_ignored);
    RUN_TEST(test_malformed_frames_return_errors_and_change_nothing);
    RUN_TEST(test_frames_for_other_ids_are_ignored);
    RUN_TEST(test_cf_with_dlc_too_short_aborts);
    RUN_TEST(test_unexpected_pdu_reported_when_new_message_replaces_reception);
    RUN_TEST(test_unexpected_pdu_not_reported_for_stray_frames);
    RUN_TEST(test_microsecond_clock_honours_exact_stmin);
    RUN_TEST(test_microsecond_clock_runs_the_millisecond_timers);
    RUN_TEST(test_single_frame_interrupts_multi_frame_reception);
    RUN_TEST(test_message_overrun_is_reported_and_old_message_kept);
    RUN_TEST(test_single_frame_larger_than_receive_buffer_is_refused);
    RUN_TEST(test_first_frame_while_message_unread_is_an_overrun);
    RUN_TEST(test_short_flow_control_frame_is_reported_and_ignored);
    RUN_TEST(test_reserved_stmin_edges_all_mean_127_ms);
    RUN_TEST(test_every_null_argument_and_config_field_is_checked_alone);
    RUN_TEST(test_single_frame_after_multi_frame_leaves_consistent_counters);
    RUN_TEST(test_receive_buffer_too_small_keeps_message);
    RUN_TEST(test_send_argument_checks);
    RUN_TEST(test_config_validation);
    RUN_TEST(test_extended_ids);
    RUN_TEST(test_random_transfers_all_arrive_intact);
    RUN_TEST(test_fd_frame_capacities);
    RUN_TEST(test_fd_every_length_arrives_intact_for_every_frame_size);
    RUN_TEST(test_fd_single_frame_header_and_padding);
    RUN_TEST(test_fd_padding_byte_is_configurable);
    RUN_TEST(test_fd_flow_control_frames_are_fd_frames_of_their_own_size);
    RUN_TEST(test_fd_unpadded_last_consecutive_frame_is_rounded_to_a_legal_length);
    RUN_TEST(test_fd_peers_with_different_frame_sizes_interoperate);
    RUN_TEST(test_fd_block_size_and_stmin_work_with_big_frames);
    RUN_TEST(test_fd_link_accepts_classic_frames_and_classic_link_accepts_fd_ones);
    RUN_TEST(test_fd_received_single_frame_rules);
    RUN_TEST(test_fd_received_first_frame_rules);
    RUN_TEST(test_fd_received_consecutive_frame_size_rules);
    RUN_TEST(test_fd_flow_control_sent_by_a_receiver_of_fd_frames);
    RUN_TEST(test_fd_config_validation);
    RUN_TEST(test_fd_ids_extended_and_fd_flag_on_every_frame);
    RUN_TEST(test_fd_random_transfers_with_random_settings);
    RUN_TEST(test_escape_first_frame_bytes_at_the_4095_boundary);
    RUN_TEST(test_escape_transfers_for_every_frame_size);
    RUN_TEST(test_escape_between_peers_with_different_frame_sizes);
    RUN_TEST(test_escape_message_larger_than_the_buffer_is_refused_with_overflow);
    RUN_TEST(test_escape_received_on_a_bare_link);
    RUN_TEST(test_receive_buffer_limits_long_messages);
    RUN_TEST(test_addressing_config_rules);
    RUN_TEST(test_extended_addressing_classic_frame_layout);
    RUN_TEST(test_mixed_addressing_can_fd_single_frame_edges);
    RUN_TEST(test_addressed_transfers_all_lengths);
    RUN_TEST(test_extended_addressing_shares_one_can_id);
    RUN_TEST(test_extended_addressing_filters_on_the_address_byte);
    RUN_TEST(test_brs_config_rule);
    RUN_TEST(test_brs_on_every_frame_both_directions);
    RUN_TEST(test_brs_sender_with_classic_peer);
    RUN_TEST(test_tx_confirm_config_rules);
    RUN_TEST(test_tx_confirm_transfers);
    RUN_TEST(test_tx_confirm_one_frame_in_flight);
    RUN_TEST(test_tx_confirm_n_as_timeout);
    RUN_TEST(test_tx_confirm_n_ar_timeout);
    RUN_TEST(test_tx_confirm_timers_start_at_confirmation);
    RUN_TEST(test_tx_confirm_lost_frame_on_the_bus);
    RUN_TEST(test_full_duplex_both_nodes_send_at_once);
    RUN_TEST(test_flow_control_and_consecutive_frames_are_not_delayed);
    RUN_TEST(test_functional_config_rules);
    RUN_TEST(test_functional_send_single_frames_only);
    RUN_TEST(test_functional_request_during_a_physical_transfer);
    RUN_TEST(test_functional_request_on_the_bus);
    RUN_TEST(test_classic_and_fd_frames_do_not_mix_in_one_message);
    RUN_TEST(test_functional_with_mixed_addressing);
    RUN_TEST(test_functional_with_extended_addressing_on_a_shared_id);
    RUN_TEST(test_functional_with_addressing_on_can_fd);
    return UNITY_END();
}
