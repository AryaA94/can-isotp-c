/* can_signal_bit_positions(): the documented bit layouts, worked out by hand. */
#include "unity.h"
#include "test_helpers.h"

void setUp(void) {}
void tearDown(void) {}

static void test_intel_positions_are_consecutive(void)
{
    can_signal_t s = make_sig(4, 12, CAN_BYTE_ORDER_INTEL, false, 1.0, 0.0);
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    uint8_t      n = 0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_bit_positions(&s, pos, &n));
    TEST_ASSERT_EQUAL_UINT8(12, n);
    for (uint8_t k = 0; k < n; k++) {
        TEST_ASSERT_EQUAL_UINT16((uint16_t)(4 + k), pos[k]); /* LSB at the start bit */
    }
}

static void test_motorola_12bit_start11(void)
{
    /* MSB-first walk: 11,10,9,8 then 23..16. pos[] is LSB first, so reversed. */
    can_signal_t s = make_sig(11, 12, CAN_BYTE_ORDER_MOTOROLA, false, 1.0, 0.0);
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    uint8_t      n = 0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_bit_positions(&s, pos, &n));
    const uint16_t want[12] = {16, 17, 18, 19, 20, 21, 22, 23, 8, 9, 10, 11};
    TEST_ASSERT_EQUAL_UINT8(12, n);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(want, pos, 12);
}

static void test_motorola_16bit_start7_is_two_whole_bytes(void)
{
    /* MSB-first: 7..0 (byte 0), then 15..8 (byte 1). k = 15 is the MSB. */
    can_signal_t s = make_sig(7, 16, CAN_BYTE_ORDER_MOTOROLA, false, 1.0, 0.0);
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    uint8_t      n = 0;
    TEST_ASSERT_EQUAL_INT(CAN_OK, can_signal_bit_positions(&s, pos, &n));
    TEST_ASSERT_EQUAL_UINT16(7, pos[15]);  /* MSB: bit 7 of byte 0 */
    TEST_ASSERT_EQUAL_UINT16(0, pos[8]);   /* last bit of byte 0 */
    TEST_ASSERT_EQUAL_UINT16(15, pos[7]);  /* jump: bit 7 of byte 1 */
    TEST_ASSERT_EQUAL_UINT16(8, pos[0]);   /* LSB: bit 0 of byte 1 */
}

static void test_errors(void)
{
    can_signal_t bad = make_sig(0, 0, CAN_BYTE_ORDER_INTEL, false, 1.0, 0.0);
    uint16_t     pos[CAN_SIGNAL_MAX_BITS];
    uint8_t      n = 99;
    TEST_ASSERT_EQUAL_INT(CAN_ERR_INVALID_SIGNAL, can_signal_bit_positions(&bad, pos, &n));
    TEST_ASSERT_EQUAL_UINT8(99, n);
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_bit_positions(NULL, pos, &n));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_bit_positions(&bad, NULL, &n));
    TEST_ASSERT_EQUAL_INT(CAN_ERR_NULL_ARG, can_signal_bit_positions(&bad, pos, NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_intel_positions_are_consecutive);
    RUN_TEST(test_motorola_12bit_start11);
    RUN_TEST(test_motorola_16bit_start7_is_two_whole_bytes);
    RUN_TEST(test_errors);
    return UNITY_END();
}
