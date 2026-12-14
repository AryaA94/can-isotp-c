#include <string.h>
#include "unity.h"
#include "libcan/can.h"
#include "libcan/isotp.h"
#include "libcan/uds.h"

void setUp(void) {}
void tearDown(void) {}

static void test_strerror_known_codes(void)
{
    TEST_ASSERT_EQUAL_STRING("ok", can_strerror(CAN_OK));
    TEST_ASSERT_EQUAL_STRING("value out of range", can_strerror(CAN_ERR_OUT_OF_RANGE));
}

static void test_strerror_unknown_code_is_not_null(void)
{
    const char *s = can_strerror((can_status_t)12345);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL_STRING("unknown status", s);
}

static void test_frame_can_hold_a_can_fd_payload(void)
{
    can_frame_t f;
    TEST_ASSERT_EQUAL_UINT(64U, (unsigned)sizeof f.data);
    TEST_ASSERT_EQUAL_UINT(64U, (unsigned)CAN_FD_MAX_DLC);
    TEST_ASSERT_EQUAL_UINT(8U, (unsigned)CAN_MAX_DLC);
}

/* The legal CAN FD payload lengths are exactly 0..8, 12, 16, 20, 24, 32, 48, 64. Check every
 * byte value, so no length is wrongly accepted or refused. */
static void test_fd_length_validity_over_every_byte_value(void)
{
    static const uint8_t legal_above_8[] = {12, 16, 20, 24, 32, 48, 64};
    for (unsigned len = 0; len <= 255U; len++) {
        bool expected = (len <= 8U);
        for (size_t i = 0; i < sizeof legal_above_8; i++) {
            expected = expected || (len == legal_above_8[i]);
        }
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected, can_fd_length_valid((uint8_t)len), "validity");
    }
}

/* Rounding up gives the smallest legal length that is >= the input, 0 above 64. */
static void test_fd_length_round_up_over_every_byte_value(void)
{
    for (unsigned len = 0; len <= 255U; len++) {
        const uint8_t r = can_fd_length_round_up((uint8_t)len);
        if (len > 64U) {
            TEST_ASSERT_EQUAL_UINT8(0, r);
            continue;
        }
        TEST_ASSERT_TRUE(can_fd_length_valid(r));
        TEST_ASSERT_TRUE(r >= len);
        for (unsigned smaller = len; smaller < r; smaller++) {
            TEST_ASSERT_FALSE(can_fd_length_valid((uint8_t)smaller)); /* nothing legal in between */
        }
    }
}

/* The headers promise a non-NULL string for every status: check each one is real (not the
 * "unknown status" fallback), non-empty and different from all the others in its module. */
#define CHECK_STRINGS(fn, type, first, last, unknown_code)                                        \
    do {                                                                                          \
        for (int a = (int)(first); a <= (int)(last); a++) {                                       \
            const char *sa = fn((type)a);                                                         \
            TEST_ASSERT_NOT_NULL(sa);                                                             \
            TEST_ASSERT_TRUE(sa[0] != '\0');                                                      \
            TEST_ASSERT_TRUE(strcmp(sa, "unknown status") != 0);                                  \
            for (int b = a + 1; b <= (int)(last); b++) {                                          \
                TEST_ASSERT_TRUE(strcmp(sa, fn((type)b)) != 0);                                   \
            }                                                                                     \
        }                                                                                         \
        TEST_ASSERT_NOT_NULL(fn((type)(unknown_code)));                                           \
        TEST_ASSERT_EQUAL_STRING("unknown status", fn((type)(unknown_code)));                     \
    } while (0)

static void test_every_can_status_has_its_own_string(void)
{
    CHECK_STRINGS(can_strerror, can_status_t, CAN_OK, CAN_ERR_OUT_OF_RANGE, 12345);
}

static void test_every_isotp_status_has_its_own_string(void)
{
    CHECK_STRINGS(isotp_strerror, isotp_status_t, ISOTP_OK, ISOTP_ERR_NOT_PENDING, 12345);
}

static void test_every_uds_status_has_its_own_string(void)
{
    CHECK_STRINGS(uds_strerror, uds_status_t, UDS_OK, UDS_ERR_TRANSPORT, 12345);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_strerror_known_codes);
    RUN_TEST(test_strerror_unknown_code_is_not_null);
    RUN_TEST(test_frame_can_hold_a_can_fd_payload);
    RUN_TEST(test_fd_length_validity_over_every_byte_value);
    RUN_TEST(test_fd_length_round_up_over_every_byte_value);
    RUN_TEST(test_every_can_status_has_its_own_string);
    RUN_TEST(test_every_isotp_status_has_its_own_string);
    RUN_TEST(test_every_uds_status_has_its_own_string);
    return UNITY_END();
}
