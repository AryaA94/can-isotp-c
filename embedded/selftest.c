/*
 * Self-test run on the target (ARM Cortex-M4 under QEMU). It drives the three parts of
 * libcan once each through the public API: a signal round trip, an ISO-TP multi-frame
 * transfer between two links, and a UDS ReadDataByIdentifier request/response.
 * It prints one line per check and returns 0 only if all of them pass.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "libcan/can.h"
#include "libcan/isotp.h"
#include "libcan/uds.h"
#include "platform.h"

static unsigned n_failed;

static void check(const char *name, int ok)
{
    plat_puts(ok ? "PASS " : "FAIL ");
    plat_puts(name);
    plat_puts("\n");
    if (!ok) {
        ++n_failed;
    }
}

static void put_u32(uint32_t v)
{
    char buf[11];
    int  i = 10;
    buf[i] = '\0';
    do {
        buf[--i] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0U);
    plat_puts(&buf[i]);
}

static void put_size(const char *name, size_t n)
{
    plat_puts("sizeof ");
    plat_puts(name);
    plat_puts(" = ");
    put_u32((uint32_t)n);
    plat_puts(" bytes\n");
}

/* ---- 1. signals --------------------------------------------------------------------- */

static void test_signals(void)
{
    /* Intel, 16 bit unsigned, 0.25 per bit: raw 0x2710 = 10000 -> 2500.0 */
    const can_signal_t rpm = {.start_bit = 0, .length = 16, .byte_order = CAN_BYTE_ORDER_INTEL,
                              .is_signed = false, .factor = 0.25, .offset = 0.0, .min = 0.0,
                              .max = 0.0};
    can_frame_t        f = {.id = 0x100U, .extended = false, .dlc = 2U, .data = {0x10U, 0x27U}};
    double             v = -1.0;
    check("intel decode", can_signal_decode(&f, &rpm, &v) == CAN_OK && v == 2500.0);

    can_frame_t g = {.id = 0x100U, .extended = false, .dlc = 2U, .data = {0}};
    check("intel encode", can_signal_encode(&g, &rpm, 2500.0) == CAN_OK && g.data[0] == 0x10U &&
                              g.data[1] == 0x27U);

    /* Intel, 12 bit signed crossing a byte boundary, offset -40, factor 0.5 */
    const can_signal_t temp = {.start_bit = 4, .length = 12, .byte_order = CAN_BYTE_ORDER_INTEL,
                               .is_signed = true, .factor = 0.5, .offset = -40.0, .min = 0.0,
                               .max = 0.0};
    can_frame_t        h = {.id = 0x200U, .extended = false, .dlc = 2U, .data = {0}};
    double             back = 0.0;
    check("intel signed round trip",
          can_signal_encode(&h, &temp, -100.5) == CAN_OK &&
              can_signal_decode(&h, &temp, &back) == CAN_OK && back == -100.5);

    /* Motorola, start bit 3 (MSB), 8 bits across two bytes: 0x0A 0xB0 -> 0xAB = 171 */
    const can_signal_t mot = {.start_bit = 3, .length = 8, .byte_order = CAN_BYTE_ORDER_MOTOROLA,
                              .is_signed = false, .factor = 1.0, .offset = 0.0, .min = 0.0,
                              .max = 0.0};
    can_frame_t        m = {.id = 0x300U, .extended = false, .dlc = 2U, .data = {0x0AU, 0xB0U}};
    double             mv = 0.0;
    check("motorola decode", can_signal_decode(&m, &mot, &mv) == CAN_OK && mv == 171.0);

    /* errors are values, not crashes */
    can_frame_t shortf = {.id = 0x100U, .extended = false, .dlc = 1U, .data = {0x10U}};
    check("dlc too short is an error",
          can_signal_decode(&shortf, &rpm, &v) == CAN_ERR_DLC_TOO_SHORT);
}

/* ---- 2. ISO-TP ---------------------------------------------------------------------- */

#define LINK_BUF 256U
#define MSG_LEN 100U

static uint8_t rx_a[LINK_BUF], rx_b[LINK_BUF];

/* One millisecond of a loopback bus: each link may transmit one frame, the other gets it. */
static void bus_tick(isotp_link_t *a, isotp_link_t *b, uint32_t t)
{
    can_frame_t fr;
    bool        have = false;
    if (isotp_poll(a, t, &fr, &have) == ISOTP_OK && have) {
        (void)isotp_on_frame(b, &fr, t);
        if (a->cfg.tx_confirm) {
            (void)isotp_tx_confirm(a, t); /* the "driver" reports the frame sent */
        }
    }
    have = false;
    if (isotp_poll(b, t, &fr, &have) == ISOTP_OK && have) {
        (void)isotp_on_frame(a, &fr, t);
        if (b->cfg.tx_confirm) {
            (void)isotp_tx_confirm(b, t);
        }
    }
}

/* One 100-byte message from link A to link B, A sending frames of dl_a bytes, B frames of dl_b;
 * with `addressed`, extended addressing (A is node 0x10, B node 0x20, one shared CAN id);
 * with `confirm`, both links wait for a transmit confirmation after every frame. */
static void isotp_roundtrip(const char *what, uint8_t dl_a, uint8_t dl_b, bool addressed, bool confirm)
{
    isotp_config_t ca, cb;
    isotp_link_t   a, b;
    (void)isotp_config_default(&ca, 0x7E0U, 0x7E8U);
    (void)isotp_config_default(&cb, 0x7E8U, 0x7E0U);
    cb.block_size = 4U; /* receiver asks for a flow-control frame every 4 frames */
    cb.stmin = 1U;
    ca.tx_dl = dl_a;
    cb.tx_dl = dl_b;
    ca.tx_confirm = cb.tx_confirm = confirm;
    if (addressed) {
        ca.addressing = cb.addressing = ISOTP_ADDR_EXTENDED;
        ca.rx_id = 0x7E0U; /* both directions on 0x7E0, told apart by the address byte */
        cb.tx_id = 0x7E0U;
        ca.tx_addr = 0x20U; ca.rx_addr = 0x10U;
        cb.tx_addr = 0x10U; cb.rx_addr = 0x20U;
    }

    plat_puts(what);
    plat_puts(":\n");
    check("isotp init", isotp_init(&a, &ca, rx_a, sizeof rx_a) == ISOTP_OK &&
                            isotp_init(&b, &cb, rx_b, sizeof rx_b) == ISOTP_OK);

    static uint8_t msg[MSG_LEN], got[LINK_BUF];
    for (size_t i = 0; i < sizeof msg; ++i) {
        msg[i] = (uint8_t)(i * 7U + 3U);
    }
    check("isotp send starts", isotp_send(&a, msg, MSG_LEN, 0U) == ISOTP_OK);

    uint32_t t = 0U;
    while (t < 500U && !isotp_rx_ready(&b)) {
        bus_tick(&a, &b, t);
        ++t;
    }
    uint32_t n = 0U;
    check("isotp message arrives",
          isotp_rx_ready(&b) && isotp_receive(&b, got, sizeof got, &n) == ISOTP_OK &&
              n == MSG_LEN && memcmp(got, msg, MSG_LEN) == 0);
    plat_puts("  transfer took ");
    put_u32(t);
    plat_puts(" ms of simulated time\n");
}

static void test_isotp(void)
{
    isotp_roundtrip("isotp, classic CAN frames (8 bytes)", 8U, 8U, false, false);
    isotp_roundtrip("isotp, CAN FD frames (64 bytes)", 64U, 64U, false, false);
    isotp_roundtrip("isotp, CAN FD sender (24 bytes), classic receiver", 24U, 8U, false, false);
    isotp_roundtrip("isotp, extended addressing, one shared CAN id (8 bytes)", 8U, 8U, true, false);
    isotp_roundtrip("isotp, transmit confirmation after every frame (8 bytes)", 8U, 8U, false, true);
}

/* ---- 3. UDS ------------------------------------------------------------------------- */

static void test_uds(void)
{
    static const uint8_t vin[] = "TESTVIN0000000001"; /* synthetic, not a real VIN */
    static const uint8_t session = 0x01U;
    static const uds_did_t table[] = {
        {.data = vin, .did = 0xF190U, .len = (uint16_t)(sizeof vin - 1U)},
        {.data = &session, .did = 0xF186U, .len = 1U},
    };
    static uint8_t ecu_req[LINK_BUF], ecu_resp[LINK_BUF];
    static uds_ecu_t ecu;
    isotp_config_t   ct, ce;
    isotp_link_t     tester, server;

    (void)isotp_config_default(&ct, 0x7E0U, 0x7E8U);
    (void)isotp_config_default(&ce, 0x7E8U, 0x7E0U);
    check("uds init", isotp_init(&tester, &ct, rx_a, sizeof rx_a) == ISOTP_OK &&
                          isotp_init(&server, &ce, rx_b, sizeof rx_b) == ISOTP_OK &&
                          uds_ecu_init(&ecu, table, 2U, ecu_req, sizeof ecu_req, ecu_resp,
                                       sizeof ecu_resp) == UDS_OK);

    static const uint8_t request[] = {0x22U, 0xF1U, 0x90U}; /* ReadDataByIdentifier F190 */
    static const uint8_t unknown[] = {0x22U, 0x12U, 0x34U}; /* a DID the ECU does not have */
    uint8_t              reply[LINK_BUF];
    uint32_t             n = 0U;

    for (unsigned round = 0U; round < 2U; ++round) {
        const uint8_t *req = (round == 0U) ? request : unknown;
        check("uds request sent", isotp_send(&tester, req, 3U, 0U) == ISOTP_OK);
        uint32_t t = 0U;
        bool     got_reply = false;
        while (t < 500U && !got_reply) {
            bool handled = false;
            bus_tick(&tester, &server, t);
            (void)uds_ecu_service(&ecu, &server, t, &handled);
            got_reply = isotp_rx_ready(&tester);
            ++t;
        }
        check("uds reply arrives",
              got_reply && isotp_receive(&tester, reply, sizeof reply, &n) == ISOTP_OK);
        if (round == 0U) {
            /* positive reply: 62 F1 90 + the 17 VIN bytes = 20 bytes (multi-frame) */
            check("uds positive reply is 62 F1 90 + VIN",
                  n == 20U && reply[0] == 0x62U && reply[1] == 0xF1U && reply[2] == 0x90U &&
                      memcmp(&reply[3], vin, 17U) == 0);
        } else {
            /* negative reply: 7F 22 31 (requestOutOfRange) */
            check("uds negative reply is 7F 22 31",
                  n == 3U && reply[0] == 0x7FU && reply[1] == 0x22U && reply[2] == 0x31U);
        }
    }
    check("uds counters", ecu.n_requests == 2U && ecu.n_negative == 1U);
}

int main(void)
{
    plat_puts("libcan self-test\n");
    test_signals();
    test_isotp();
    test_uds();
    put_size("can_frame_t", sizeof(can_frame_t));
    put_size("can_signal_t", sizeof(can_signal_t));
    put_size("isotp_link_t", sizeof(isotp_link_t));
    put_size("uds_ecu_t", sizeof(uds_ecu_t));
    plat_puts(n_failed == 0U ? "ALL PASSED\n" : "SOME FAILED\n");
    return n_failed == 0U ? 0 : 1;
}
