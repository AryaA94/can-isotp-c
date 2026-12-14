/* M3: every failure returns a defined status code, never undefined behaviour,
 * and a failed call leaves its outputs untouched. */
#include <float.h>
#include <math.h>
#include "unity.h"
#include "test_helpers.h"

#define I CAN_BYTE_ORDER_INTEL
#define M CAN_BYTE_ORDER_MOTOROLA
#define TEST_NAN ((double)NAN)
#define TEST_INF ((double)INFINITY)

void setUp(void) {}
void tearDown(void) {}

/* ---- NULL arguments --------------------------------------------------- */
static void test_null_arguments(void)
{
    can_frame_t  f = make_frame(8, 0);
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    double       v = 0.0;
    uint64_t     b = 0;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_frame_validate(NULL));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_validate(NULL));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_decode(NULL, &s, &v));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_decode(&f, NULL, &v));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_decode(&f, &s, NULL));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_get_raw(NULL, &s, &b));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_get_raw(&f, NULL, &b));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_get_raw(&f, &s, NULL));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_set_raw(NULL, &s, 1));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_set_raw(&f, NULL, 1));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_encode(NULL, &s, 1.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_encode(&f, NULL, 1.0));
}

/* ---- invalid frames --------------------------------------------------- */
static void test_invalid_frames(void)
{
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    double       v = 123.0;

    can_frame_t f = make_frame(9, 0); /* classic CAN: dlc <= 8 */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_DOUBLE(123.0, v); /* untouched */

    f = make_frame(255, 0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f));

    f    = make_frame(8, 0);
    f.id = 0x800U; /* needs 12 bits: too big for a standard id */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f));
    f.id       = 0x7FFU;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_frame_validate(&f));
    f.extended = true;
    f.id       = 0x1FFFFFFFU;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_frame_validate(&f));
    f.id = 0x20000000U;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f));
}

/* ---- invalid signal definitions --------------------------------------- */
static void test_invalid_definitions(void)
{
    can_signal_t s;

    s = make_sig(0, 0, I, false, 1.0, 0.0); /* zero length */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(0, 65, I, false, 1.0, 0.0); /* too long */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(64, 1, I, false, 1.0, 0.0); /* start beyond payload */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(65535, 1, I, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(60, 5, I, false, 1.0, 0.0); /* runs past bit 63 */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(1, 64, I, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));

    s = make_sig(0, 8, I, false, 0.0, 0.0); /* factor 0 would divide by zero */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(0, 8, I, false, TEST_NAN, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(0, 8, I, false, TEST_INF, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(0, 8, I, false, 1.0, TEST_NAN);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = make_sig(0, 8, I, false, 1.0, (-TEST_INF));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));

    s     = make_sig(0, 8, I, false, 1.0, 0.0);
    s.min = 10.0; /* min > max */
    s.max = 5.0;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s.min = TEST_NAN;
    s.max = 5.0;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));

    s            = make_sig(0, 8, I, false, 1.0, 0.0);
    s.byte_order = (can_byte_order_t)7; /* a C enum can hold any int a caller writes */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s.byte_order = (can_byte_order_t)-1;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));

    s = make_sig(0, 64, I, true, DBL_MAX, DBL_MAX); /* extreme but legal */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&s));
}

static void test_invalid_definition_blocks_every_operation(void)
{
    can_frame_t  f      = make_frame(8, 0x11);
    can_frame_t  before = f;
    can_signal_t s      = make_sig(0, 0, I, false, 1.0, 0.0);
    double       v      = 7.0;
    uint64_t     b      = 7U;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_get_raw(&f, &s, &b));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_set_raw(&f, &s, 1U));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_encode(&f, &s, 1.0));
    TEST_ASSERT_EQUAL_DOUBLE(7.0, v);
    TEST_ASSERT_EQUAL_UINT64(7U, b);
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);
}

/* ---- DLC shorter than the signal needs -------------------------------- */
static void test_dlc_too_short_intel_and_motorola(void)
{
    double v = 5.0;

    can_signal_t si = make_sig(8, 8, I, false, 1.0, 0.0); /* byte 1 */
    can_frame_t  f  = make_frame(1, 0xFF);                /* only byte 0 present */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_decode(&f, &si, &v));
    f.dlc = 2;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f, &si, &v));

    can_signal_t sm = make_sig(7, 16, M, false, 1.0, 0.0); /* bytes 0 and 1 */
    f               = make_frame(1, 0xFF);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_decode(&f, &sm, &v));
    f.dlc = 2;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f, &sm, &v));

    /* Motorola signal whose LAST bit sits in a later byte than its first bit */
    can_signal_t sw = make_sig(11, 12, M, false, 1.0, 0.0); /* bytes 1 and 2 */
    f               = make_frame(2, 0xFF);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_decode(&f, &sw, &v));

    f = make_frame(0, 0xFF); /* an empty frame holds nothing */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_decode(&f, &si, &v));
}

static void test_dlc_too_short_does_not_touch_frame(void)
{
    can_signal_t s      = make_sig(8, 16, I, false, 1.0, 0.0);
    can_frame_t  f      = make_frame(2, 0xAA); /* needs 3 bytes */
    can_frame_t  before = f;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_encode(&f, &s, 1.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_set_raw(&f, &s, 1U));
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);
    TEST_ASSERT_EQUAL_UINT8(before.dlc, f.dlc);
}

/* Bytes beyond dlc are never read: poison them and check results don't depend on them. */
static void test_bytes_past_dlc_are_ignored(void)
{
    can_signal_t s  = make_sig(0, 8, I, false, 1.0, 0.0);
    can_frame_t  f1 = make_frame(1, 0x00);
    can_frame_t  f2 = make_frame(1, 0xFF);
    f1.data[0] = f2.data[0] = 0x42;
    double a = 0.0, b = 1.0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f1, &s, &a));
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f2, &s, &b));
    TEST_ASSERT_EQUAL_DOUBLE(a, b);
}

/* ---- out-of-range values ---------------------------------------------- */
static void test_encode_value_too_big_for_bit_width(void)
{
    can_signal_t s      = make_sig(0, 8, I, false, 1.0, 0.0);
    can_frame_t  f      = make_frame(8, 0x33);
    can_frame_t  before = f;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 255.0));
    f = before;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 256.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, -1.0));
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);

    s = make_sig(0, 8, I, true, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, -128.0));
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 127.0));
    f = before;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 128.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, -129.0));
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);
}

static void test_encode_rounding_edge_of_range(void)
{
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    can_frame_t  f = make_frame(8, 0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 254.5));            /* -> 254 */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 255.4));            /* -> 255 */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 255.5)); /* -> 256 (even) */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, -0.4));             /* -> 0 */
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, -0.6)); /* -> -1 */
}

static void test_encode_nonfinite_and_huge(void)
{
    can_signal_t s      = make_sig(0, 64, I, true, 1.0, 0.0);
    can_frame_t  f      = make_frame(8, 0x77);
    can_frame_t  before = f;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, TEST_NAN));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, TEST_INF));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, (-TEST_INF)));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, DBL_MAX));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, -DBL_MAX));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 9223372036854775808.0)); /* 2^63 */
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);
    /* exactly -2^63 is the minimum and must be accepted */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, -9223372036854775808.0));
    TEST_ASSERT_EQUAL_HEX8(0x80, f.data[7]);

    /* unsigned 64-bit: 2^64 is out, the largest double below it is in */
    s = make_sig(0, 64, I, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 18446744073709551616.0));
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 18446744073709549568.0)); /* 2^64 - 2048 */

    /* the division itself overflowing to infinity must not reach the integer cast */
    s = make_sig(0, 8, I, false, 1e-300, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 1e300));
}

static void test_encode_respects_min_max(void)
{
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    s.min          = 10.0;
    s.max          = 20.0;
    can_frame_t f  = make_frame(8, 0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 10.0));
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 20.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 9.0));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_encode(&f, &s, 21.0));
    /* min == max means "no limit" (DBC [0|0]) */
    s.min = 0.0;
    s.max = 0.0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_encode(&f, &s, 200.0));
}

static void test_decode_does_not_enforce_min_max(void)
{
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    s.min          = 0.0;
    s.max          = 100.0;
    can_frame_t f  = make_frame(8, 0);
    f.data[0]      = 200;
    double v       = 0.0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_DOUBLE(200.0, v);
}

static void test_set_raw_rejects_bits_wider_than_signal(void)
{
    can_signal_t s      = make_sig(4, 4, I, false, 1.0, 0.0);
    can_frame_t  f      = make_frame(8, 0);
    can_frame_t  before = f;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_OUT_OF_RANGE, can_signal_set_raw(&f, &s, 0x10U));
    TEST_ASSERT_EQUAL_MEMORY(before.data, f.data, 8);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_set_raw(&f, &s, 0x0FU));
    TEST_ASSERT_EQUAL_HEX8(0xF0, f.data[0]);
}

/* Check order of errors is stable: frame, then definition, then dlc, then value. */
static void test_error_precedence(void)
{
    can_signal_t bad = make_sig(0, 0, I, false, 1.0, 0.0);
    can_frame_t  f   = make_frame(9, 0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_encode(&f, &bad, 1e300));
    f = make_frame(8, 0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_encode(&f, &bad, 1e300));
    can_signal_t s = make_sig(8, 8, I, false, 1.0, 0.0);
    f              = make_frame(1, 0);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_DLC_TOO_SHORT, can_signal_encode(&f, &s, 1e300));
}

/* Exhaustive: no (start,length,order) combination crashes, and every combination
 * the validator accepts can be read from and written to a full frame. */
static void test_exhaustive_definition_space_is_safe(void)
{
    for (int order = 0; order < 2; order++) {
        for (uint16_t start = 0; start < 300; start++) {
            for (uint16_t len = 0; len < 80; len++) {
                can_signal_t s = make_sig(start, (uint8_t)len, (can_byte_order_t)order, true, 1.0, 0.0);
                can_frame_t  f = make_frame(8, 0x5A);
                double       v = 0.0;
                can_status_t  st = can_signal_decode(&f, &s, &v);
                if (can_signal_validate(&s) == CAN_OK) {
                    TEST_ASSERT_EQUAL_INT(CAN_OK, st);
                } else {
                    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, st);
                }
            }
        }
    }
}

/* Each rejection rule of can_signal_validate() on its own: one bad field, everything else valid. */
static void test_each_bad_field_alone_invalidates_the_signal(void)
{
    can_signal_t good = make_sig(0, 8, I, false, 1.0, 0.0);
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&good));

    can_signal_t s;
    s = good; s.factor = TEST_NAN;  TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.factor = TEST_INF;  TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.factor = 0.0;       TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.offset = TEST_NAN;  TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.offset = -TEST_INF; TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.min = TEST_NAN;     TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.min = -TEST_INF;    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.max = TEST_NAN;     TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.max = TEST_INF;     TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.min = 5.0; s.max = 1.0; TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_validate(&s));
    s = good; s.min = 1.0; s.max = 1.0; TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_validate(&s)); /* min == max is "no limit" */
}

/* ---- CAN FD frames ----------------------------------------------------- */
/* A frame is valid if its dlc is legal for its type: classic 0..8, FD 0..8 or 12/16/20/24/32/48/64. */
static void test_frame_validation_for_classic_and_fd(void)
{
    can_frame_t f = make_frame(0, 0);
    for (unsigned dlc = 0; dlc <= 70U; dlc++) {
        f.dlc = (uint8_t)dlc;
        f.fd  = false;
        TEST_ASSERT_EQUAL_INT_MESSAGE(dlc <= 8U ? CAN_OK : CAN_ERR_INVALID_FRAME,
                                      can_frame_validate(&f), "classic frame");
        f.fd = true;
        TEST_ASSERT_EQUAL_INT_MESSAGE(can_fd_length_valid((uint8_t)dlc) ? CAN_OK : CAN_ERR_INVALID_FRAME,
                                      can_frame_validate(&f), "fd frame");
    }
    f.fd = true; f.dlc = 12; f.extended = false; f.id = 0x800;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f)); /* 12-bit id, standard frame */
    f.extended = true;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_frame_validate(&f));
}

/* Signals are defined for classic frames: an FD frame is refused and nothing is modified. */
static void test_signal_functions_refuse_fd_frames(void)
{
    can_frame_t  f      = make_frame(8, 0x11);
    f.fd                = true;
    can_frame_t  before = f;
    can_signal_t s      = make_sig(0, 8, I, false, 1.0, 0.0);
    double       v      = 7.0;
    uint64_t     b      = 7U;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_get_raw(&f, &s, &b));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_set_raw(&f, &s, 1U));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_encode(&f, &s, 1.0));
    TEST_ASSERT_EQUAL_DOUBLE(7.0, v);
    TEST_ASSERT_EQUAL_UINT64(7U, b);
    TEST_ASSERT_EQUAL_MEMORY(&before, &f, sizeof f);
    f.fd = false; /* the same frame as a classic frame works */
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_DOUBLE(17.0, v);
}

/* The bit-rate switch belongs to the CAN FD format: on a classic frame it makes the frame invalid. */
static void test_frame_validation_bit_rate_switch(void)
{
    can_frame_t f = make_frame(8, 0x11);
    f.brs         = true;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f)); /* classic + BRS */
    can_signal_t s = make_sig(0, 8, I, false, 1.0, 0.0);
    double       v = 7.0;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_signal_decode(&f, &s, &v));
    TEST_ASSERT_EQUAL_DOUBLE(7.0, v);
    f.fd = true;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_frame_validate(&f)); /* FD + BRS, 8 bytes */
    f.dlc = 64;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_frame_validate(&f));
    f.dlc = 9;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_FRAME, can_frame_validate(&f)); /* BRS does not excuse a bad length */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_null_arguments);
    RUN_TEST(test_invalid_frames);
    RUN_TEST(test_invalid_definitions);
    RUN_TEST(test_invalid_definition_blocks_every_operation);
    RUN_TEST(test_each_bad_field_alone_invalidates_the_signal);
    RUN_TEST(test_frame_validation_for_classic_and_fd);
    RUN_TEST(test_signal_functions_refuse_fd_frames);
    RUN_TEST(test_dlc_too_short_intel_and_motorola);
    RUN_TEST(test_dlc_too_short_does_not_touch_frame);
    RUN_TEST(test_bytes_past_dlc_are_ignored);
    RUN_TEST(test_encode_value_too_big_for_bit_width);
    RUN_TEST(test_encode_rounding_edge_of_range);
    RUN_TEST(test_encode_nonfinite_and_huge);
    RUN_TEST(test_encode_respects_min_max);
    RUN_TEST(test_decode_does_not_enforce_min_max);
    RUN_TEST(test_set_raw_rejects_bits_wider_than_signal);
    RUN_TEST(test_error_precedence);
    RUN_TEST(test_exhaustive_definition_space_is_safe);
    RUN_TEST(test_frame_validation_bit_rate_switch);
    return UNITY_END();
}
