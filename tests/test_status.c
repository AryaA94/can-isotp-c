#include <string.h>
#include "unity.h"
#include "libcan/can.h"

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

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_strerror_known_codes);
    RUN_TEST(test_strerror_unknown_code_is_not_null);
    RUN_TEST(test_frame_is_classic_can_sized);
    return UNITY_END();
}
