/* M2: Motorola (big-endian) signals. start_bit is the signal's MSB; after bit 0
 * of a byte the signal continues at bit 7 of the NEXT byte (bit number + 15). */
#include <math.h>
#include "unity.h"
#include "test_helpers.h"

#define M CAN_BYTE_ORDER_MOTOROLA
#define ASSERT_EXACT(expected, actual) TEST_ASSERT_DOUBLE_WITHIN(0.0, (expected), (actual))

void setUp(void) {}
void tearDown(void) {}

static double decode_ok(const can_frame_t *f, const can_signal_t *s)
{
    double v = -999999.0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(f, s, &v));
    return v;
}

static void test_16bit_start7_is_plain_big_endian(void)
{
    can_signal_t s = make_sig(7, 16, M, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0x12;
    f.data[1]      = 0x34;
    ASSERT_EXACT(4660.0, decode_ok(&f, &s)); /* 0x1234 */
}

static void test_12bit_start11_uses_low_nibble_of_first_byte(void)
{
    /* bits 11,10,9,8 (low nibble of byte1) then 23..16 (byte2) */
    can_signal_t s = make_sig(11, 12, M, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[1]      = 0xFA; /* upper nibble 0xF is NOT part of the signal */
    f.data[2]      = 0xBC;
    ASSERT_EXACT(2748.0, decode_ok(&f, &s)); /* 0xABC */
}

static void test_4bit_start3(void)
{
    can_signal_t s = make_sig(3, 4, M, false, 1.0, 0.0); /* bits 3..0 of byte 0 */
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0xB6;
    ASSERT_EXACT(6.0, decode_ok(&f, &s));
}

static void test_wrap_from_bit0_jumps_plus15(void)
{
    /* start 1, 10 bits: bits 1,0 then 15..8 -> raw = (byte0 & 3) << 8 | byte1 */
    can_signal_t s = make_sig(1, 10, M, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0xFF;
    f.data[1]      = 0xFF;
    ASSERT_EXACT(1023.0, decode_ok(&f, &s));
    f.data[0] = 0x02;
    f.data[1] = 0x01;
    ASSERT_EXACT(513.0, decode_ok(&f, &s)); /* 0b10_0000_0001 */
}

static void test_signed_16bit_motorola(void)
{
    can_signal_t s = make_sig(7, 16, M, true, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0xFF;
    f.data[1]      = 0xFE;
    ASSERT_EXACT(-2.0, decode_ok(&f, &s));
}

static void test_factor_offset_motorola(void)
{
    can_signal_t s = make_sig(15, 16, M, false, 0.01, -50.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[1]      = 0x27; /* 0x2710 = 10000 */
    f.data[2]      = 0x10;
    ASSERT_EXACT(10000.0 * 0.01 + -50.0, decode_ok(&f, &s));
}

static void test_encode_motorola_preserves_neighbours(void)
{
    can_signal_t s = make_sig(11, 12, M, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0xF0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 2748.0)); /* 0xABC */
    TEST_ASSERT_EQUAL_HEX8(0xF0, f.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFA, f.data[1]); /* upper nibble kept, low nibble = 0xA */
    TEST_ASSERT_EQUAL_HEX8(0xBC, f.data[2]);
    TEST_ASSERT_EQUAL_HEX8(0xF0, f.data[3]);
}

static void test_encode_negative_motorola(void)
{
    can_signal_t s = make_sig(7, 16, M, true, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, -2.0));
    TEST_ASSERT_EQUAL_HEX8(0xFF, f.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFE, f.data[1]);
}

static void test_full_64bit_big_endian(void)
{
    can_signal_t s = make_sig(7, 64, M, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    for (uint8_t i = 0; i < 8; i++) {
        f.data[i] = (uint8_t)(i + 1U);
    }
    ASSERT_EXACT((double)UINT64_C(0x0102030405060708), decode_ok(&f, &s));
}

static void test_layouts_that_walk_off_the_payload_are_invalid(void)
{
    /* start 63 = MSB of byte 7: 8 bits (63..56) fit, a 9th would be bit 71. */
    can_signal_t s = make_sig(63, 8, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&s));
    s = make_sig(63, 9, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    /* start 56 = LSB of byte 7, so as an MSB only 1 bit is available. */
    s = make_sig(56, 1, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&s));
    s = make_sig(56, 2, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    /* full 64-bit big-endian signal must start at bit 7 */
    s = make_sig(7, 64, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&s));
    s = make_sig(63, 64, M, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
}

/* Over all 4096 (start, length) pairs: exactly the 2080 that fit are accepted,
 * each round-trips, and writing a signal never disturbs bits outside it. */
static void test_all_layouts_roundtrip_and_count(void)
{
    unsigned valid = 0, invalid = 0;
    for (uint16_t start = 0; start < 64; start++) {
        for (uint8_t len = 1; len <= 64; len++) {
            can_signal_t s = make_sig(start, len, M, false, 1.0, 0.0);
            if (can_signal_validate(&s) != CAN_OK) {
                invalid++;
                continue;
            }
            valid++;
            const uint64_t mask = (len == 64U) ? UINT64_MAX : ((UINT64_C(1) << len) - 1U);
            const uint64_t pats[3] = {0U, mask, UINT64_C(0x9E3779B97F4A7C15) & mask};
            for (unsigned p = 0; p < 3; p++) {
                can_frame_t f = make_frame(8, 0xA5);
                can_frame_t g = f;
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_set_raw(&f, &s, pats[p]));
                uint64_t got = ~pats[p];
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_get_raw(&f, &s, &got));
                TEST_ASSERT_EQUAL_UINT64(pats[p], got);
                /* number of changed bits can't exceed the signal length */
                unsigned diff = 0;
                for (unsigned i = 0; i < 8; i++) {
                    unsigned x = (unsigned)(f.data[i] ^ g.data[i]);
                    while (x != 0U) { diff += x & 1U; x >>= 1; }
                }
                TEST_ASSERT_TRUE(diff <= len);
                /* setting the all-ones pattern then zeros leaves other bits as before */
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_set_raw(&f, &s, 0U));
                can_frame_t z = g;
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_set_raw(&z, &s, 0U));
                TEST_ASSERT_EQUAL_MEMORY(z.data, f.data, 8);
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT(2080U, valid);
    TEST_ASSERT_EQUAL_UINT(2016U, invalid);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_16bit_start7_is_plain_big_endian);
    RUN_TEST(test_12bit_start11_uses_low_nibble_of_first_byte);
    RUN_TEST(test_4bit_start3);
    RUN_TEST(test_wrap_from_bit0_jumps_plus15);
    RUN_TEST(test_signed_16bit_motorola);
    RUN_TEST(test_factor_offset_motorola);
    RUN_TEST(test_encode_motorola_preserves_neighbours);
    RUN_TEST(test_encode_negative_motorola);
    RUN_TEST(test_full_64bit_big_endian);
    RUN_TEST(test_layouts_that_walk_off_the_payload_are_invalid);
    RUN_TEST(test_all_layouts_roundtrip_and_count);
    return UNITY_END();
}
