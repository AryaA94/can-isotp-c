/* M1: Intel (little-endian) signals. Expected values are worked out by hand
 * in the comments, independent of the implementation. */
#include <math.h>
#include "unity.h"
#include "test_helpers.h"

#define I CAN_BYTE_ORDER_INTEL

void setUp(void) {}
void tearDown(void) {}

#define ASSERT_EXACT(expected, actual) TEST_ASSERT_DOUBLE_WITHIN(0.0, (expected), (actual))

static double decode_ok(const can_frame_t *f, const can_signal_t *s)
{
    double v = -999999.0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(f, s, &v));
    return v;
}

static void test_byte_aligned_8bit_unsigned(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    f.data[0]      = 0xAB;
    ASSERT_EXACT(171.0, decode_ok(&f, &s)); /* 0xAB = 171 */
}

static void test_16bit_is_little_endian(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(0, 16, I, false, 1.0, 0.0);
    f.data[0]      = 0x34; /* least significant byte first */
    f.data[1]      = 0x12;
    ASSERT_EXACT(4660.0, decode_ok(&f, &s)); /* 0x1234 = 4660 */
}

static void test_factor_and_offset(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(8, 8, I, false, 0.5, -40.0);
    f.data[1]      = 100;
    ASSERT_EXACT(10.0, decode_ok(&f, &s)); /* 100*0.5 - 40 */
}

static void test_signed_8bit(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(0, 8, I, true, 1.0, 0.0);
    f.data[0]      = 0xFF;
    ASSERT_EXACT(-1.0, decode_ok(&f, &s));
    f.data[0] = 0x80;
    ASSERT_EXACT(-128.0, decode_ok(&f, &s));
    f.data[0] = 0x7F;
    ASSERT_EXACT(127.0, decode_ok(&f, &s));
}

static void test_signed_12bit_crossing_byte_boundary(void)
{
    /* bits 4..15: low nibble of byte0 is NOT part of the signal. */
    can_signal_t s = make_sig(4, 12, I, true, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0xF0;
    f.data[1]      = 0xFF; /* all 12 bits set -> -1 */
    ASSERT_EXACT(-1.0, decode_ok(&f, &s));

    f = make_frame(8, 0);
    f.data[1] = 0x80; /* only bit 15 = signal's MSB -> -2048 */
    ASSERT_EXACT(-2048.0, decode_ok(&f, &s));

    f         = make_frame(8, 0);
    f.data[0] = 0x0F; /* bits 0..3 belong to a neighbour: must be ignored */
    ASSERT_EXACT(0.0, decode_ok(&f, &s));
}

static void test_unsigned_10bit_unaligned(void)
{
    /* bits 6..15. raw = (byte0 >> 6) | (byte1 << 2) = 3 | (0xA5 << 2) = 663 */
    can_signal_t s = make_sig(6, 10, I, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[0]      = 0xC0;
    f.data[1]      = 0xA5;
    ASSERT_EXACT(663.0, decode_ok(&f, &s));
}

static void test_one_bit_signal_at_last_bit(void)
{
    can_signal_t s = make_sig(63, 1, I, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    f.data[7]      = 0x80;
    ASSERT_EXACT(1.0, decode_ok(&f, &s));
    f.data[7] = 0x7F;
    ASSERT_EXACT(0.0, decode_ok(&f, &s));
}

static void test_64bit_signals(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t u = make_sig(0, 64, I, false, 1.0, 0.0);
    for (uint8_t i = 0; i < 8; i++) {
        f.data[i] = (uint8_t)(i + 1U);
    }
    ASSERT_EXACT((double)UINT64_C(0x0807060504030201), decode_ok(&f, &u));

    can_signal_t sg = make_sig(0, 64, I, true, 1.0, 0.0);
    f               = make_frame(8, 0xFF);
    ASSERT_EXACT(-1.0, decode_ok(&f, &sg));

    f         = make_frame(8, 0);
    f.data[7] = 0x80; /* INT64_MIN */
    ASSERT_EXACT(-9223372036854775808.0, decode_ok(&f, &sg));
}

static void test_encode_writes_only_its_own_bits(void)
{
    can_frame_t  f = make_frame(8, 0xEE);
    can_signal_t s = make_sig(8, 8, I, false, 0.5, -40.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 10.0)); /* raw = (10+40)/0.5 = 100 */
    TEST_ASSERT_EQUAL_HEX8(0xEE, f.data[0]);
    TEST_ASSERT_EQUAL_HEX8(100, f.data[1]);
    TEST_ASSERT_EQUAL_HEX8(0xEE, f.data[2]);
}

static void test_encode_clears_bits_it_owns(void)
{
    can_frame_t  f = make_frame(8, 0xFF);
    can_signal_t s = make_sig(4, 8, I, false, 1.0, 0.0); /* bits 4..11 */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 0.0));
    TEST_ASSERT_EQUAL_HEX8(0x0F, f.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xF0, f.data[1]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, f.data[2]);
}

static void test_encode_negative_signed(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(4, 12, I, true, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, -1.0));
    TEST_ASSERT_EQUAL_HEX8(0xF0, f.data[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFF, f.data[1]);
}

static void test_encode_rounds_half_to_even(void)
{
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 2.5));
    TEST_ASSERT_EQUAL_HEX8(2, f.data[0]); /* 2.5 -> 2 */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 3.5));
    TEST_ASSERT_EQUAL_HEX8(4, f.data[0]); /* 3.5 -> 4 */
}

/* Every (start, length) Intel layout: raw set -> get must be identity, and
 * must not disturb any bit outside the signal. */
static void test_raw_roundtrip_all_layouts(void)
{
    unsigned layouts = 0;
    for (uint16_t start = 0; start < 64; start++) {
        for (uint8_t len = 1; len <= 64U - start; len++) {
            can_signal_t s    = make_sig(start, len, I, false, 1.0, 0.0);
            uint64_t     mask = (len == 64U) ? UINT64_MAX : ((UINT64_C(1) << len) - 1U);
            const uint64_t patterns[3] = {0U, mask, UINT64_C(0xA5A5A5A5A5A5A5A5) & mask};
            for (unsigned p = 0; p < 3; p++) {
                can_frame_t f = make_frame(8, 0x5A);
                can_frame_t before = f;
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_set_raw(&f, &s, patterns[p]));
                uint64_t got = ~patterns[p];
                TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_get_raw(&f, &s, &got));
                TEST_ASSERT_EQUAL_UINT64(patterns[p], got);
                /* bits outside the signal unchanged */
                uint64_t b = 0, a = 0;
                for (int i = 7; i >= 0; i--) {
                    b = (b << 8) | before.data[i];
                    a = (a << 8) | f.data[i];
                }
                uint64_t outside = ~(mask << start);
                TEST_ASSERT_EQUAL_UINT64(b & outside, a & outside);
            }
            layouts++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(2080U, layouts); /* 64+63+...+1 */
}

/* Physical round trip for signed and unsigned extremes (widths <= 52 so every
 * integer is exactly representable as a double). */
static void test_physical_roundtrip_extremes(void)
{
    for (uint16_t start = 0; start < 64; start += 3) {
        for (uint8_t len = 1; len <= 52U && len <= 64U - start; len += 3) {
            for (int sgn = 0; sgn < 2; sgn++) {
                can_signal_t s  = make_sig(start, len, I, sgn != 0, 0.25, 3.0);
                double       lo = sgn ? -ldexp(1.0, len - 1) : 0.0;
                double       hi = sgn ? ldexp(1.0, len - 1) - 1.0 : ldexp(1.0, len) - 1.0;
                const double raws[3] = {lo, hi, (sgn && len > 1) ? -1.0 : 0.0};
                for (unsigned i = 0; i < 3; i++) {
                    double      phys = raws[i] * 0.25 + 3.0;
                    can_frame_t f    = make_frame(8, 0);
                    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, phys));
                    ASSERT_EXACT(phys, decode_ok(&f, &s));
                }
            }
        }
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_byte_aligned_8bit_unsigned);
    RUN_TEST(test_16bit_is_little_endian);
    RUN_TEST(test_factor_and_offset);
    RUN_TEST(test_signed_8bit);
    RUN_TEST(test_signed_12bit_crossing_byte_boundary);
    RUN_TEST(test_unsigned_10bit_unaligned);
    RUN_TEST(test_one_bit_signal_at_last_bit);
    RUN_TEST(test_64bit_signals);
    RUN_TEST(test_encode_writes_only_its_own_bits);
    RUN_TEST(test_encode_clears_bits_it_owns);
    RUN_TEST(test_encode_negative_signed);
    RUN_TEST(test_encode_rounds_half_to_even);
    RUN_TEST(test_raw_roundtrip_all_layouts);
    RUN_TEST(test_physical_roundtrip_extremes);
    return UNITY_END();
}
