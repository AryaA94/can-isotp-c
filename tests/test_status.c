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

static void test_frame_is_classic_can_sized(void)
{
    can_frame_t f;
    TEST_ASSERT_EQUAL_UINT(8U, (unsigned)sizeof f.data);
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
    CHECK_STRINGS(isotp_strerror, isotp_status_t, ISOTP_OK, ISOTP_ERR_NO_MESSAGE, 12345);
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
    RUN_TEST(test_frame_is_classic_can_sized);
    RUN_TEST(test_every_can_status_has_its_own_string);
    RUN_TEST(test_every_isotp_status_has_its_own_string);
    RUN_TEST(test_every_uds_status_has_its_own_string);
    return UNITY_END();
}
