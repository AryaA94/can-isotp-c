/* M4: SocketCAN log line parser. */
#include <string.h>
#include "unity.h"
#include "logfile.h"

void setUp(void) {}
void tearDown(void) {}

static void test_standard_frame(void)
{
    log_entry_t e;
    TEST_ASSERT_EQUAL_INT(LOG_OK, log_parse_line("(1436509052.249713) vcan0 123#DEADBEEF\n", &e));
    TEST_ASSERT_EQUAL_STRING("1436509052.249713", e.timestamp);
    TEST_ASSERT_EQUAL_STRING("vcan0", e.iface);
    TEST_ASSERT_EQUAL_HEX32(0x123, e.frame.id);
    TEST_ASSERT_FALSE(e.frame.extended);
    TEST_ASSERT_EQUAL_UINT8(4, e.frame.dlc);
    uint8_t want[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    TEST_ASSERT_EQUAL_MEMORY(want, e.frame.data, 4);
}

static void test_extended_frame_dots_lowercase_crlf(void)
{
    log_entry_t e;
    TEST_ASSERT_EQUAL_INT(LOG_OK, log_parse_line("(1.5) can0 18ffe100#01.02.0a\r\n", &e));
    TEST_ASSERT_TRUE(e.frame.extended);
    TEST_ASSERT_EQUAL_HEX32(0x18FFE100, e.frame.id);
    TEST_ASSERT_EQUAL_UINT8(3, e.frame.dlc);
    TEST_ASSERT_EQUAL_HEX8(0x0A, e.frame.data[2]);
}

static void test_empty_data_and_full_data(void)
{
    log_entry_t e;
    TEST_ASSERT_EQUAL_INT(LOG_OK, log_parse_line("(1) can0 100#", &e));
    TEST_ASSERT_EQUAL_UINT8(0, e.frame.dlc);
    TEST_ASSERT_EQUAL_INT(LOG_OK, log_parse_line("(1) can0 100#0102030405060708", &e));
    TEST_ASSERT_EQUAL_UINT8(8, e.frame.dlc);
}

static void test_skips(void)
{
    log_entry_t e;
    TEST_ASSERT_EQUAL_INT(LOG_SKIP, log_parse_line("", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP, log_parse_line("\n", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP, log_parse_line("   \r\n", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP, log_parse_line("# a comment", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP_REMOTE, log_parse_line("(1) can0 123#R", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP_REMOTE, log_parse_line("(1) can0 123#R8", &e));
    TEST_ASSERT_EQUAL_INT(LOG_SKIP_FD, log_parse_line("(1) can0 123##1AABB", &e));
}

static void test_malformed_lines(void)
{
    log_entry_t e;
    const char *bad[] = {
        "garbage",
        "(1 can0 123#00",              /* missing ) */
        "() can0 123#00",              /* empty timestamp */
        "(1.2.3) can0 123#00",         /* two dots */
        "(abc) can0 123#00",
        "(1) 123#00",                  /* no interface: id parsed as iface, then no id */
        "(1) can0 12#00",              /* 2 id digits */
        "(1) can0 1234#00",            /* 4 id digits */
        "(1) can0 800#00",             /* 0x800 too big for 3 digits? (3 digits max 0xFFF > 0x7FF) */
        "(1) can0 20000000#00",        /* > 29 bits */
        "(1) can0 123#0",              /* odd nibble */
        "(1) can0 123#001",            /* odd nibble */
        "(1) can0 123#000102030405060708", /* 9 bytes */
        "(1) can0 123#GG",
        "(1) can0 123#00 extra",       /* trailing garbage */
        "(1) can0 123 00",             /* missing # */
        "(1) can0 12345678901#00",     /* id too long */
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(LOG_ERR_SYNTAX, log_parse_line(bad[i], &e), bad[i]);
    }
    TEST_ASSERT_EQUAL_INT(LOG_ERR_SYNTAX, log_parse_line(NULL, &e));
    TEST_ASSERT_EQUAL_INT(LOG_ERR_SYNTAX, log_parse_line("(1) can0 123#00", NULL));
}

static void test_field_length_limits(void)
{
    log_entry_t e;
    char        line[256];
    /* timestamp of 40 digits exceeds the 31-char buffer */
    (void)memset(line, 0, sizeof line);
    strcpy(line, "(");
    for (int i = 0; i < 40; i++) strcat(line, "1");
    strcat(line, ") can0 123#00");
    TEST_ASSERT_EQUAL_INT(LOG_ERR_SYNTAX, log_parse_line(line, &e));
    /* interface name of 40 chars exceeds 31 */
    strcpy(line, "(1) ");
    for (int i = 0; i < 40; i++) strcat(line, "x");
    strcat(line, " 123#00");
    TEST_ASSERT_EQUAL_INT(LOG_ERR_SYNTAX, log_parse_line(line, &e));
    /* exactly 31 chars is fine */
    strcpy(line, "(1) ");
    for (int i = 0; i < 31; i++) strcat(line, "x");
    strcat(line, " 123#00");
    TEST_ASSERT_EQUAL_INT(LOG_OK, log_parse_line(line, &e));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_standard_frame);
    RUN_TEST(test_extended_frame_dots_lowercase_crlf);
    RUN_TEST(test_empty_data_and_full_data);
    RUN_TEST(test_skips);
    RUN_TEST(test_malformed_lines);
    RUN_TEST(test_field_length_limits);
    return UNITY_END();
}
