/* Simulated UDS ECU, service 0x22. Expected reply bytes are written out by hand from the
 * message format in uds.h, not produced by the code under test. All data is synthetic. */
#include <string.h>

#include "unity.h"
#include "loopback.h"
#include "libcan/uds.h"

static const uint8_t VIN[17]  = {'T', 'E', 'S', 'T', 'V', 'I', 'N', '0', '0',
                                 '0', '0', '0', '0', '0', '0', '0', '1'};
static const uint8_t SESSION[1] = {0x01};
static const uint8_t SERIAL[9]  = {'S', 'N', '-', '0', '0', '0', '0', '4', '2'};
static uint8_t       big300[300];
static uint8_t       big4092[4092];

static uds_did_t     table[5];
static uds_ecu_t     ecu;
static uint8_t       ecu_req[64], ecu_resp[4095];

static sim_bus_t      bus;
static isotp_config_t ca, cb;
static uint8_t        rxa[4095], rxb[64], got[4095];

#define OK(x) TEST_ASSERT_EQUAL_INT(ISOTP_OK, (x))
#define UOK(x) TEST_ASSERT_EQUAL_INT(UDS_OK, (x))

void setUp(void)
{
    for (unsigned i = 0; i < sizeof big300; i++) big300[i] = (uint8_t)(i * 3U + 1U);
    for (unsigned i = 0; i < sizeof big4092; i++) big4092[i] = (uint8_t)(i * 5U + (i >> 8));
    table[0] = (uds_did_t){.did = 0xF190U, .data = VIN, .len = sizeof VIN};
    table[1] = (uds_did_t){.did = 0xF186U, .data = SESSION, .len = sizeof SESSION};
    table[2] = (uds_did_t){.did = 0xF18CU, .data = SERIAL, .len = sizeof SERIAL};
    table[3] = (uds_did_t){.did = 0x1234U, .data = big300, .len = sizeof big300};
    table[4] = (uds_did_t){.did = 0xBEEFU, .data = big4092, .len = sizeof big4092};
    UOK(uds_ecu_init(&ecu, table, 5, ecu_req, sizeof ecu_req, ecu_resp, sizeof ecu_resp));
    OK(isotp_config_default(&ca, 0x7E0U, 0x7E8U)); /* tester */
    OK(isotp_config_default(&cb, 0x7E8U, 0x7E0U)); /* ECU */
}
void tearDown(void) {}

/* ---------------------------------------------------------------- the pure request handler */
static void expect_reply(const uint8_t *req, uint16_t rl, const uint8_t *want, uint16_t wl)
{
    uint16_t n = 0;
    UOK(uds_handle_request(&ecu, req, rl, &n));
    TEST_ASSERT_EQUAL_UINT16(wl, n);
    TEST_ASSERT_EQUAL_MEMORY(want, ecu.resp, wl);
}

static void test_read_one_did(void)
{
    const uint8_t req[]  = {0x22, 0xF1, 0x86};
    const uint8_t want[] = {0x62, 0xF1, 0x86, 0x01};
    expect_reply(req, sizeof req, want, sizeof want);
}

static void test_read_vin(void)
{
    const uint8_t req[]  = {0x22, 0xF1, 0x90};
    const uint8_t want[] = {0x62, 0xF1, 0x90, 'T', 'E', 'S', 'T', 'V', 'I', 'N', '0', '0',
                            '0',  '0',  '0',  '0', '0', '0', '0', '1'};
    expect_reply(req, sizeof req, want, sizeof want); /* 3 + 17 = 20 bytes */
}

static void test_several_dids_come_back_in_request_order(void)
{
    const uint8_t req[]  = {0x22, 0xF1, 0x8C, 0xF1, 0x86, 0xF1, 0x8C};
    const uint8_t want[] = {0x62, 0xF1, 0x8C, 'S', 'N', '-', '0', '0', '0', '0', '4', '2',
                            0xF1, 0x86, 0x01, 0xF1, 0x8C, 'S', 'N', '-', '0', '0', '0', '0',
                            '4',  '2'}; /* a repeated DID is simply repeated */
    expect_reply(req, sizeof req, want, sizeof want);
}

static void test_wrong_service_is_0x11(void)
{
    const uint8_t r1[] = {0x10, 0x01}, w1[] = {0x7F, 0x10, 0x11};
    const uint8_t r2[] = {0x19}, w2[] = {0x7F, 0x19, 0x11};
    const uint8_t r3[] = {0x62, 0xF1, 0x86}, w3[] = {0x7F, 0x62, 0x11}; /* a reply is not a request */
    const uint8_t r4[] = {0x00}, w4[] = {0x7F, 0x00, 0x11};
    expect_reply(r1, sizeof r1, w1, sizeof w1);
    expect_reply(r2, sizeof r2, w2, sizeof w2);
    expect_reply(r3, sizeof r3, w3, sizeof w3);
    expect_reply(r4, sizeof r4, w4, sizeof w4);
}

static void test_bad_length_is_0x13(void)
{
    const uint8_t w[]   = {0x7F, 0x22, 0x13};
    const uint8_t r1[]  = {0x22};                         /* no DID */
    const uint8_t r2[]  = {0x22, 0xF1};                   /* half a DID */
    const uint8_t r3[]  = {0x22, 0xF1, 0x90, 0xF1};       /* one and a half DIDs */
    const uint8_t r4[]  = {0x22, 0xF1, 0x90, 0xF1, 0x86, 0xF1}; /* two and a half */
    expect_reply(r1, sizeof r1, w, sizeof w);
    expect_reply(r2, sizeof r2, w, sizeof w);
    expect_reply(r3, sizeof r3, w, sizeof w);
    expect_reply(r4, sizeof r4, w, sizeof w);
}

static void test_length_error_wins_over_unknown_did(void)
{
    const uint8_t req[] = {0x22, 0x00, 0x00, 0x00}; /* unknown DID AND a half DID */
    const uint8_t w[]   = {0x7F, 0x22, 0x13};
    expect_reply(req, sizeof req, w, sizeof w);
}

static void test_unknown_did_is_0x31_and_the_whole_request_is_refused(void)
{
    const uint8_t w[]  = {0x7F, 0x22, 0x31};
    const uint8_t r1[] = {0x22, 0x00, 0x00};
    const uint8_t r2[] = {0x22, 0xF1, 0x90, 0x12, 0x35}; /* one good DID, one unknown: no partial reply */
    const uint8_t r3[] = {0x22, 0x12, 0x35, 0xF1, 0x90};
    expect_reply(r1, sizeof r1, w, sizeof w);
    expect_reply(r2, sizeof r2, w, sizeof w);
    expect_reply(r3, sizeof r3, w, sizeof w);
}

static void test_response_too_long_is_0x14(void)
{
    const uint8_t w[]  = {0x7F, 0x22, 0x14};
    const uint8_t r1[] = {0x22, 0xF1, 0x90};
    uint8_t       small[19]; /* the VIN reply needs 20 */
    uds_ecu_t     e2;
    UOK(uds_ecu_init(&e2, table, 5, ecu_req, sizeof ecu_req, small, sizeof small));
    uint16_t n = 0;
    UOK(uds_handle_request(&e2, r1, sizeof r1, &n));
    TEST_ASSERT_EQUAL_UINT16(3, n);
    TEST_ASSERT_EQUAL_MEMORY(w, small, 3);
    /* exactly 20 fits */
    uint8_t exact[20];
    UOK(uds_ecu_init(&e2, table, 5, ecu_req, sizeof ecu_req, exact, sizeof exact));
    UOK(uds_handle_request(&e2, r1, sizeof r1, &n));
    TEST_ASSERT_EQUAL_UINT16(20, n);
    TEST_ASSERT_EQUAL_HEX8(0x62, exact[0]);
    /* ISO-TP's 4095-byte limit: 1 + 2 + 4092 = 4095 fits, one more byte would not */
    const uint8_t rb[] = {0x22, 0xBE, 0xEF};
    UOK(uds_handle_request(&ecu, rb, sizeof rb, &n));
    TEST_ASSERT_EQUAL_UINT16(4095, n);
    const uint8_t rb2[] = {0x22, 0xBE, 0xEF, 0xF1, 0x86}; /* 4095 + 3 */
    UOK(uds_handle_request(&ecu, rb2, sizeof rb2, &n));
    TEST_ASSERT_EQUAL_UINT16(3, n);
    TEST_ASSERT_EQUAL_HEX8(0x14, ecu_resp[2]);
}

static void test_handler_argument_errors(void)
{
    const uint8_t req[] = {0x22, 0xF1, 0x86};
    uint16_t      n     = 77;
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_handle_request(NULL, req, 3, &n));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_handle_request(&ecu, NULL, 3, &n));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_handle_request(&ecu, req, 3, NULL));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_LENGTH, uds_handle_request(&ecu, req, 0, &n));
    TEST_ASSERT_EQUAL_UINT16(77, n); /* untouched on error */
    TEST_ASSERT_NOT_NULL(uds_strerror((uds_status_t)99));
}

static void test_init_validation(void)
{
    uds_ecu_t e;
    uds_did_t t[2];
    uint8_t   rq[8], rs[8];
    t[0] = (uds_did_t){.did = 0x0001U, .data = SESSION, .len = 1};
    t[1] = (uds_did_t){.did = 0x0002U, .data = SESSION, .len = 1};
    UOK(uds_ecu_init(&e, t, 2, rq, 8, rs, 8));
    UOK(uds_ecu_init(&e, NULL, 0, rq, 8, rs, 8)); /* an empty table is legal: everything is 0x31 */
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_init(NULL, t, 2, rq, 8, rs, 8));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_init(&e, NULL, 2, rq, 8, rs, 8));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_init(&e, t, 2, NULL, 8, rs, 8));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_init(&e, t, 2, rq, 8, NULL, 8));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 0, rs, 8));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 2));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 4096));
    t[1].did = 0x0001U; /* duplicate */
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 8));
    t[1].did = 0x0002U;
    t[1].len = 0;
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 8));
    t[1].len = 4093; /* 1 + 2 + 4093 = 4096 can never be sent */
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 8));
    t[1].len  = 1;
    t[1].data = NULL;
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_init(&e, t, 2, rq, 8, rs, 8));
}

/* Random requests: the handler must always return a well-formed reply. */
static void test_random_requests_always_give_a_well_formed_reply(void)
{
    uint32_t x = 99U;
#define RND() (x ^= x << 13, x ^= x >> 17, x ^= x << 5, x)
    const uint16_t known[] = {0xF190, 0xF186, 0xF18C, 0x1234, 0xBEEF, 0x0000, 0xFFFF};
    uint8_t        req[64];
    for (unsigned i = 0; i < 5000; i++) {
        const uint16_t rl = (uint16_t)(1U + RND() % 40U);
        for (uint16_t k = 0; k < rl; k++) req[k] = (uint8_t)RND();
        if ((RND() & 3U) != 0U) { /* mostly start like a real request, with DIDs from a small set */
            req[0] = 0x22;
            for (uint16_t k = 1; k + 1U < rl; k += 2U) {
                const uint16_t d = known[RND() % (sizeof known / sizeof known[0])];
                req[k]           = (uint8_t)(d >> 8);
                req[k + 1U]      = (uint8_t)d;
            }
        }
        uint16_t n = 0;
        UOK(uds_handle_request(&ecu, req, rl, &n));
        TEST_ASSERT_TRUE(n >= 3U && n <= sizeof ecu_resp);
        if (ecu_resp[0] == 0x7F) {
            TEST_ASSERT_EQUAL_UINT16(3, n);
            TEST_ASSERT_EQUAL_HEX8(req[0], ecu_resp[1]);
            const uint8_t nrc = ecu_resp[2];
            TEST_ASSERT_TRUE(nrc == 0x11 || nrc == 0x13 || nrc == 0x14 || nrc == 0x31);
        } else {
            /* positive: re-parse it against the table, DID by DID, and compare to the request */
            TEST_ASSERT_EQUAL_HEX8(0x62, ecu_resp[0]);
            uint16_t pos = 1, di = 0;
            while (pos < n) {
                const uint16_t did = (uint16_t)((ecu_resp[pos] << 8) | ecu_resp[pos + 1U]);
                TEST_ASSERT_EQUAL_UINT16((uint16_t)((req[1U + 2U * di] << 8) | req[2U + 2U * di]), did);
                const uds_did_t *d = NULL;
                for (unsigned t = 0; t < 5; t++) if (table[t].did == did) d = &table[t];
                TEST_ASSERT_NOT_NULL(d);
                TEST_ASSERT_EQUAL_MEMORY(d->data, &ecu_resp[pos + 2U], d->len);
                pos = (uint16_t)(pos + 2U + d->len);
                di++;
            }
            TEST_ASSERT_EQUAL_UINT16(n, pos);
            TEST_ASSERT_EQUAL_UINT16((rl - 1U) / 2U, di);
        }
    }
}

/* ---------------------------------------------------------------- end to end over ISO-TP */
static void ecu_bus_start(void)
{
    OK(sim_init(&bus, &ca, rxa, (uint16_t)sizeof rxa, &cb, rxb, (uint16_t)sizeof rxb));
}

/* Tester = node 0 (0x7E0 -> 0x7E8). ECU = node 1. Run until everything is idle. */
static void run_ecu(uint32_t max_ms)
{
    for (uint32_t t = 0; t < max_ms; t++) {
        sim_step(&bus);
        bool handled = false;
        UOK(uds_ecu_service(&ecu, &bus.node[1], bus.now, &handled));
        if (sim_quiet(&bus) && !isotp_rx_ready(&bus.node[1])) {
            return;
        }
    }
    TEST_FAIL_MESSAGE("bus did not go quiet");
}

static uint16_t ask(const uint8_t *req, uint16_t rl)
{
    OK(isotp_send(&bus.node[0], req, rl, bus.now));
    run_ecu(20000);
    TEST_ASSERT_EQUAL_UINT(0, bus.n_err[0] + bus.n_err[1]);
    uint32_t n = 0;
    OK(isotp_receive(&bus.node[0], got, sizeof got, &n));
    return (uint16_t)n; /* got holds 4095 bytes, so n fits */
}

static void test_vin_over_the_bus_is_one_first_frame_and_two_consecutive_frames(void)
{
    ecu_bus_start();
    const uint8_t req[] = {0x22, 0xF1, 0x90};
    const uint16_t n    = ask(req, sizeof req);
    TEST_ASSERT_EQUAL_UINT16(20, n);
    TEST_ASSERT_EQUAL_HEX8(0x62, got[0]);
    TEST_ASSERT_EQUAL_MEMORY("TESTVIN0000000001", &got[3], 17);
    /* tester: 1 single frame + 1 flow control; ECU: 1 first frame + 2 consecutive frames */
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, 0));
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, 3));
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 1, 1));
    TEST_ASSERT_EQUAL_UINT(2, sim_count(&bus, 1, 2));
    TEST_ASSERT_EQUAL_UINT(5, bus.n_trace);
    /* the exact first frame: PCI 0x10 | length 20 = 0x14, then 62 F1 90 'T' 'E' 'S' */
    const can_frame_t *ff = &bus.trace[1].frame;
    const uint8_t      want_ff[8] = {0x10, 0x14, 0x62, 0xF1, 0x90, 'T', 'E', 'S'};
    TEST_ASSERT_EQUAL_HEX32(0x7E8, ff->id);
    TEST_ASSERT_EQUAL_MEMORY(want_ff, ff->data, 8);
    /* request on 0x7E0 as a single frame: 03 22 F1 90 */
    const uint8_t want_sf[4] = {0x03, 0x22, 0xF1, 0x90};
    TEST_ASSERT_EQUAL_HEX32(0x7E0, bus.trace[0].frame.id);
    TEST_ASSERT_EQUAL_MEMORY(want_sf, bus.trace[0].frame.data, 4);
    TEST_ASSERT_EQUAL_UINT32(1, ecu.n_requests);
    TEST_ASSERT_EQUAL_UINT32(0, ecu.n_negative);
}

static void test_short_reply_is_a_single_frame(void)
{
    ecu_bus_start();
    const uint8_t req[] = {0x22, 0xF1, 0x86};
    TEST_ASSERT_EQUAL_UINT16(4, ask(req, sizeof req));
    const uint8_t want[] = {0x62, 0xF1, 0x86, 0x01};
    TEST_ASSERT_EQUAL_MEMORY(want, got, 4);
    TEST_ASSERT_EQUAL_UINT(2, bus.n_trace); /* request SF + reply SF, no flow control */
    TEST_ASSERT_EQUAL_UINT8(0x04, bus.trace[1].frame.data[0]);
}

static void test_negative_replies_over_the_bus(void)
{
    ecu_bus_start();
    const uint8_t r1[] = {0x22, 0x12, 0x35}, w1[] = {0x7F, 0x22, 0x31};
    const uint8_t r2[] = {0x10, 0x03}, w2[] = {0x7F, 0x10, 0x11};
    const uint8_t r3[] = {0x22, 0xF1}, w3[] = {0x7F, 0x22, 0x13};
    TEST_ASSERT_EQUAL_UINT16(3, ask(r1, sizeof r1));
    TEST_ASSERT_EQUAL_MEMORY(w1, got, 3);
    TEST_ASSERT_EQUAL_UINT16(3, ask(r2, sizeof r2));
    TEST_ASSERT_EQUAL_MEMORY(w2, got, 3);
    TEST_ASSERT_EQUAL_UINT16(3, ask(r3, sizeof r3));
    TEST_ASSERT_EQUAL_MEMORY(w3, got, 3);
    TEST_ASSERT_EQUAL_UINT32(3, ecu.n_requests);
    TEST_ASSERT_EQUAL_UINT32(3, ecu.n_negative);
}

static void test_large_reply_with_block_size_and_stmin_from_the_tester(void)
{
    ca.block_size = 4; /* the tester receives the reply, so these are its flow-control rules */
    ca.stmin      = 2;
    ecu_bus_start();
    const uint8_t req[] = {0x22, 0x12, 0x34}; /* 300-byte DID -> 303-byte reply */
    TEST_ASSERT_EQUAL_UINT16(303, ask(req, sizeof req));
    TEST_ASSERT_EQUAL_HEX8(0x62, got[0]);
    TEST_ASSERT_EQUAL_MEMORY(big300, &got[3], 300);
    const unsigned cfs = (303U - 6U + 6U) / 7U; /* ceil(297/7) = 43 */
    TEST_ASSERT_EQUAL_UINT(43, cfs);
    TEST_ASSERT_EQUAL_UINT(43, sim_count(&bus, 1, 2));
    TEST_ASSERT_EQUAL_UINT(1U + (43U - 1U) / 4U, sim_count(&bus, 0, 3)); /* 11 flow controls */
}

static void test_largest_possible_reply_4095_bytes(void)
{
    ecu_bus_start();
    const uint8_t req[] = {0x22, 0xBE, 0xEF};
    TEST_ASSERT_EQUAL_UINT16(4095, ask(req, sizeof req));
    TEST_ASSERT_EQUAL_HEX8(0x62, got[0]);
    TEST_ASSERT_EQUAL_MEMORY(big4092, &got[3], 4092);
}

static void test_multi_frame_request_with_many_dids(void)
{
    ecu_bus_start();
    uint8_t req[1 + 2 * 20];
    req[0] = 0x22;
    for (unsigned i = 0; i < 20; i++) {
        req[1 + 2 * i] = 0xF1;
        req[2 + 2 * i] = (uint8_t)((i & 1U) ? 0x86 : 0x8C);
    }
    /* 10 x (F18C + 9 bytes) + 10 x (F186 + 1 byte) = 10*11 + 10*3 = 140, plus the 62 */
    TEST_ASSERT_EQUAL_UINT16(141, ask(req, sizeof req));
    TEST_ASSERT_EQUAL_UINT(1, sim_count(&bus, 0, 1)); /* the 41-byte request was multi-frame */
    TEST_ASSERT_EQUAL_HEX8(0x62, got[0]);
    TEST_ASSERT_EQUAL_HEX8(0x8C, got[2]);
    TEST_ASSERT_EQUAL_HEX8(0x86, got[2 + 11]);
}

static void test_back_to_back_requests(void)
{
    ecu_bus_start();
    for (unsigned i = 0; i < 30; i++) {
        const uint8_t r_vin[]  = {0x22, 0xF1, 0x90};
        const uint8_t r_sess[] = {0x22, 0xF1, 0x86};
        const bool    vin      = (i % 3U) != 0U;
        const uint16_t n       = vin ? ask(r_vin, 3) : ask(r_sess, 3);
        TEST_ASSERT_EQUAL_UINT16(vin ? 20 : 4, n);
    }
    TEST_ASSERT_EQUAL_UINT32(30, ecu.n_requests);
}

/* ---------------------------------------------------------------- the service() glue */
static void test_service_waits_while_a_reply_is_still_being_sent(void)
{
    isotp_link_t link;
    uint8_t      buf[64];
    OK(isotp_init(&link, &cb, buf, sizeof buf));
    const uint8_t sf[] = {0x03, 0x22, 0xF1, 0x86};
    can_frame_t   f;
    memset(&f, 0, sizeof f);
    f.id = 0x7E0;
    f.dlc = 4;
    memcpy(f.data, sf, 4);
    OK(isotp_on_frame(&link, &f, 0));
    OK(isotp_send(&link, SERIAL, sizeof SERIAL, 0)); /* the link is busy with something else */
    bool handled = true;
    UOK(uds_ecu_service(&ecu, &link, 0, &handled));
    TEST_ASSERT_FALSE(handled);
    TEST_ASSERT_TRUE(isotp_rx_ready(&link)); /* the request is still waiting, not lost */
}

static void test_service_rejects_a_request_buffer_smaller_than_the_link(void)
{
    isotp_link_t link;
    uint8_t      big[200];
    uds_ecu_t    e;
    uint8_t      rq[64];
    UOK(uds_ecu_init(&e, table, 5, rq, sizeof rq, ecu_resp, sizeof ecu_resp));
    OK(isotp_init(&link, &cb, big, sizeof big)); /* could receive 200 bytes, ECU holds 64 */
    bool handled = true;
    TEST_ASSERT_EQUAL_INT(UDS_ERR_INVALID_CONFIG, uds_ecu_service(&e, &link, 0, &handled));
    TEST_ASSERT_FALSE(handled);
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_service(NULL, &link, 0, &handled));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_service(&e, NULL, 0, &handled));
    TEST_ASSERT_EQUAL_INT(UDS_ERR_NULL_ARG, uds_ecu_service(&e, &link, 0, NULL));
}

static void test_service_with_nothing_waiting_does_nothing(void)
{
    isotp_link_t link;
    uint8_t      buf[64];
    OK(isotp_init(&link, &cb, buf, sizeof buf));
    bool handled = true;
    UOK(uds_ecu_service(&ecu, &link, 0, &handled));
    TEST_ASSERT_FALSE(handled);
    TEST_ASSERT_EQUAL_UINT32(0, ecu.n_requests);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_read_one_did);
    RUN_TEST(test_read_vin);
    RUN_TEST(test_several_dids_come_back_in_request_order);
    RUN_TEST(test_wrong_service_is_0x11);
    RUN_TEST(test_bad_length_is_0x13);
    RUN_TEST(test_length_error_wins_over_unknown_did);
    RUN_TEST(test_unknown_did_is_0x31_and_the_whole_request_is_refused);
    RUN_TEST(test_response_too_long_is_0x14);
    RUN_TEST(test_handler_argument_errors);
    RUN_TEST(test_init_validation);
    RUN_TEST(test_random_requests_always_give_a_well_formed_reply);
    RUN_TEST(test_vin_over_the_bus_is_one_first_frame_and_two_consecutive_frames);
    RUN_TEST(test_short_reply_is_a_single_frame);
    RUN_TEST(test_negative_replies_over_the_bus);
    RUN_TEST(test_large_reply_with_block_size_and_stmin_from_the_tester);
    RUN_TEST(test_largest_possible_reply_4095_bytes);
    RUN_TEST(test_multi_frame_request_with_many_dids);
    RUN_TEST(test_back_to_back_requests);
    RUN_TEST(test_service_waits_while_a_reply_is_still_being_sent);
    RUN_TEST(test_service_rejects_a_request_buffer_smaller_than_the_link);
    RUN_TEST(test_service_with_nothing_waiting_does_nothing);
    return UNITY_END();
}
