/* M4: DBC subset parser (host tool, allocates). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "unity.h"
#include "dbc.h"

void setUp(void) {}
void tearDown(void) {}

static dbc_status_t parse(const char *s, dbc_db_t *db, dbc_diag_t *d)
{
    return dbc_parse(s, strlen(s), db, d);
}

static const char *GOOD =
    "VERSION \"x\"\n\nNS_ :\n\nBU_: A B\n\n"
    "BO_ 256 Engine: 8 A\n"
    " SG_ Speed : 0|16@1+ (0.25,0) [0|16383.75] \"rpm\" B\n"
    " SG_ Temp : 16|8@1- (1,-40) [-40|215] \"degC\" B\n"
    "\n"
    "BO_ 2566910208 Cruise: 8 A\n"
    " SG_ Set : 15|8@0+ (1,0) [0|255] \"km/h\" B,A\n"
    "CM_ SG_ 256 Speed \"a comment\";\n"
    "VAL_ 256 Speed 0 \"zero\" ;\n";

static void test_parses_messages_and_signals(void)
{
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(DBC_OK, parse(GOOD, &db, &d));
    TEST_ASSERT_EQUAL_UINT(2, db.n_messages);

    const dbc_message_t *m = dbc_find(&db, 256, false);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_STRING("Engine", m->name);
    TEST_ASSERT_EQUAL_UINT8(8, m->dlc);
    TEST_ASSERT_EQUAL_UINT(2, m->n_signals);
    TEST_ASSERT_EQUAL_STRING("Speed", m->signals[0].name);
    TEST_ASSERT_EQUAL_STRING("rpm", m->signals[0].unit);
    TEST_ASSERT_EQUAL_UINT16(0, m->signals[0].sig.start_bit);
    TEST_ASSERT_EQUAL_UINT8(16, m->signals[0].sig.length);
    TEST_ASSERT_EQUAL_INT(CAN_BYTE_ORDER_INTEL, m->signals[0].sig.byte_order);
    TEST_ASSERT_FALSE(m->signals[0].sig.is_signed);
    TEST_ASSERT_EQUAL_DOUBLE(0.25, m->signals[0].sig.factor);
    TEST_ASSERT_EQUAL_DOUBLE(16383.75, m->signals[0].sig.max);
    TEST_ASSERT_TRUE(m->signals[1].sig.is_signed);
    TEST_ASSERT_EQUAL_DOUBLE(-40.0, m->signals[1].sig.offset);

    /* DBC marks extended ids with bit 31; the stored id has it removed */
    const dbc_message_t *e = dbc_find(&db, 0x18FFF100U, true);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE(e->extended);
    TEST_ASSERT_EQUAL_INT(CAN_BYTE_ORDER_MOTOROLA, e->signals[0].sig.byte_order);
    TEST_ASSERT_NULL(dbc_find(&db, 0x18FFF100U, false)); /* std/ext are distinct */
    TEST_ASSERT_NULL(dbc_find(&db, 999, false));
    dbc_free(&db);
    dbc_free(&db); /* second free is harmless */
}

static void test_empty_and_ignored_only(void)
{
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(DBC_OK, dbc_parse("", 0, &db, &d));
    TEST_ASSERT_EQUAL_UINT(0, db.n_messages);
    dbc_free(&db);
    TEST_ASSERT_EQUAL_INT(DBC_OK, parse("VERSION \"1\"\nNS_ :\nBS_:\nBU_: X\n", &db, &d));
    TEST_ASSERT_EQUAL_UINT(0, db.n_messages);
    dbc_free(&db);
}

static void test_crlf_and_no_trailing_newline(void)
{
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(
        DBC_OK, parse("BO_ 1 M: 2 N\r\n SG_ S : 0|8@1+ (1,0) [0|0] \"\" N", &db, &d));
    TEST_ASSERT_EQUAL_UINT(1, db.messages[0].n_signals);
    dbc_free(&db);
}

static void expect_fail(const char *text, dbc_status_t want, size_t want_line)
{
    dbc_db_t   db;
    dbc_diag_t d;
    dbc_status_t st = parse(text, &db, &d);
    TEST_ASSERT_EQUAL_INT_MESSAGE(want, st, text);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(want_line, d.line, text);
    TEST_ASSERT_EQUAL_UINT(0, db.n_messages); /* failure leaves the db empty */
    TEST_ASSERT_NULL(db.messages);
    dbc_free(&db);
}

static void test_syntax_errors_report_line_numbers(void)
{
    expect_fail("SG_ S : 0|8@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 1);     /* before BO_ */
    expect_fail("BO_ x M: 8 N\n", DBC_ERR_SYNTAX, 1);
    expect_fail("BO_ 1 M 8 N\n", DBC_ERR_SYNTAX, 1);                          /* missing ':' */
    expect_fail("\nBO_ 1 M: 8 N\n SG_ S : 0|8@2+ (1,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 3);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1* (1,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1;0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1,0) [0|0] \"unterminated N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 99999999999999999999 M: 8 N\n", DBC_ERR_SYNTAX, 1);       /* overflow */
}

static void test_semantic_and_unsupported_errors(void)
{
    expect_fail("BO_ 1 M: 9 N\n", DBC_ERR_UNSUPPORTED, 1); /* classic CAN only */
    expect_fail("BO_ 1 M: 8 N\n SG_ S M : 0|8@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_UNSUPPORTED, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S m0 : 0|8@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_UNSUPPORTED, 2);
    expect_fail("BO_ 1 M: 8 N\nBO_ 1 M2: 8 N\n", DBC_ERR_SEMANTIC, 2);          /* duplicate id */
    expect_fail("BO_ 4096 M: 8 N\n", DBC_ERR_SEMANTIC, 1);                       /* > 11 bits */
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|0@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_SEMANTIC, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|65@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_SEMANTIC, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 60|8@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_SEMANTIC, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (0,0) [0|0] \"\" N\n", DBC_ERR_SEMANTIC, 2);  /* factor 0 */
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1,0) [5|1] \"\" N\n", DBC_ERR_SEMANTIC, 2); /* min>max */
    expect_fail("BO_ 1 M: 2 N\n SG_ S : 8|16@1+ (1,0) [0|0] \"\" N\n", DBC_ERR_SEMANTIC, 2); /* > dlc */
    /* numbers must be plain finite decimals: no nan/inf/hex floats */
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (nan,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1,0) [0|inf] \"\" N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (0x1p3,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 2);
    expect_fail("BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1e999,0) [0|0] \"\" N\n", DBC_ERR_SYNTAX, 2); /* overflows to inf */
}

static void test_embedded_nul_and_garbage_do_not_crash(void)
{
    dbc_db_t   db;
    dbc_diag_t d;
    const char with_nul[] = "BO_ 1 M: 8 N\n SG_ S : 0|8@1+ (1,0) [0|0] \"\" N\nBO_ 2 \0 junk\n";
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SYNTAX, dbc_parse(with_nul, sizeof with_nul - 1, &db, &d));
    dbc_free(&db);
    const char bytes[] = {(char)0xFF, (char)0xFE, 'B', 'O', '_', ' ', '\n', '\0', '"'};
    (void)dbc_parse(bytes, sizeof bytes, &db, &d);
    dbc_free(&db);
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SYNTAX, dbc_parse(NULL, 5, &db, &d));
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SYNTAX, dbc_parse("x", 1, NULL, &d));
    TEST_ASSERT_EQUAL_INT(DBC_OK, dbc_parse("x", 1, &db, NULL)); /* diag is optional */
    dbc_free(&db);
}

static void test_many_messages_grow_dynamically(void)
{
    char *buf = malloc(200000);
    TEST_ASSERT_NOT_NULL(buf);
    size_t n = 0;
    for (int i = 1; i <= 2000; i++) {
        n += (size_t)sprintf(buf + n, "BO_ %d M%d: 8 N\n SG_ S : 0|8@1+ (1,0) [0|0] \"\" N\n", i % 2048, i);
    }
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(DBC_OK, dbc_parse(buf, n, &db, &d));
    TEST_ASSERT_EQUAL_UINT(2000, db.n_messages);
    TEST_ASSERT_NOT_NULL(dbc_find(&db, 1500, false));
    dbc_free(&db);
    free(buf);
}

/* Real-world DBCs (e.g. the commaai/opendbc files) carry Vector's pseudo-message for signals that are not
 * on any frame: "BO_ 3221225472 VECTOR__INDEPENDENT_SIG_MSG: 0 Vector__XXX". It is not a CAN
 * message, so it must be skipped together with its signals, not rejected for its huge id. */
static void test_vector_independent_signals_message_is_skipped(void)
{
    static const char *const dbc =
        "BO_ 3221225472 VECTOR__INDEPENDENT_SIG_MSG: 0 Vector__XXX\n"
        " SG_ Loose : 0|8@1+ (1,0) [0|255] \"\" Vector__XXX\n"
        "\n"
        "BO_ 256 Engine: 8 A\n"
        " SG_ Speed : 0|16@1+ (1,0) [0|0] \"rpm\" B\n"
        "BO_ 1073741824 VECTOR__INDEPENDENT_SIG_MSG: 0 Vector__XXX\n"
        " SG_ Loose2 : 40|30@0+ (1,0) [0|0] \"\" Vector__XXX\n";
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(DBC_OK, parse(dbc, &db, &d));
    TEST_ASSERT_EQUAL_UINT(1, db.n_messages);
    const dbc_message_t *m = dbc_find(&db, 256, false);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT(1, m->n_signals); /* the loose signals did not leak into Engine */
    TEST_ASSERT_EQUAL_STRING("Speed", m->signals[0].name);
    dbc_free(&db);
}

/* The skip applies to that one name only: a real message with a bad id is still an error, and
 * a signal line with no message before it is still an error. */
static void test_skip_is_limited_to_the_pseudo_message(void)
{
    dbc_db_t   db;
    dbc_diag_t d;
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SEMANTIC,
                          parse("BO_ 3221225472 NotThePseudoMessage: 0 X\n", &db, &d));
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SYNTAX,
                          parse(" SG_ A : 0|8@1+ (1,0) [0|0] \"\" X\n", &db, &d));
    /* the skip ends at the next BO_: a bad signal under a real message is still an error */
    TEST_ASSERT_EQUAL_INT(DBC_ERR_SYNTAX,
                          parse("BO_ 1 VECTOR__INDEPENDENT_SIG_MSG: 0 X\n"
                                " SG_ B : 0|8@1+ (1,0) [0|0] \"\" X\n"
                                "BO_ 256 E: 8 A\n"
                                " SG_ C : bad\n", &db, &d));
}

/* SIG_VALTYPE_ marks a signal as IEEE float (1) or double (2). libcan decodes integers only, so
 * reading such a file and printing integer values would be silently wrong: it must be an error.
 * Type 0 (explicitly integer) and malformed lines are still ignored like any other line. */
static void test_float_and_double_signals_are_rejected_not_misread(void)
{
    static const char *const head = "BO_ 256 M: 8 A\n SG_ F : 0|32@1+ (1,0) [0|0] \"\" B\n";
    char                     text[256];
    dbc_db_t                 db;
    dbc_diag_t               d;

    (void)snprintf(text, sizeof text, "%sSIG_VALTYPE_ 256 F : 1;\n", head);
    TEST_ASSERT_EQUAL_INT(DBC_ERR_UNSUPPORTED, parse(text, &db, &d));
    TEST_ASSERT_EQUAL_UINT(3, d.line);
    TEST_ASSERT_NOT_NULL(strstr(d.msg, "SIG_VALTYPE_"));
    TEST_ASSERT_EQUAL_UINT(0, db.n_messages);

    (void)snprintf(text, sizeof text, "%sSIG_VALTYPE_ 256 F : 2;\n", head);
    TEST_ASSERT_EQUAL_INT(DBC_ERR_UNSUPPORTED, parse(text, &db, &d));

    (void)snprintf(text, sizeof text, "%sSIG_VALTYPE_ 256 F : 0;\n", head);
    TEST_ASSERT_EQUAL_INT(DBC_OK, parse(text, &db, &d));
    dbc_free(&db);

    (void)snprintf(text, sizeof text, "%sSIG_VALTYPE_ nonsense\n", head);
    TEST_ASSERT_EQUAL_INT(DBC_OK, parse(text, &db, &d));
    dbc_free(&db);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parses_messages_and_signals);
    RUN_TEST(test_empty_and_ignored_only);
    RUN_TEST(test_crlf_and_no_trailing_newline);
    RUN_TEST(test_syntax_errors_report_line_numbers);
    RUN_TEST(test_semantic_and_unsupported_errors);
    RUN_TEST(test_embedded_nul_and_garbage_do_not_crash);
    RUN_TEST(test_many_messages_grow_dynamically);
    RUN_TEST(test_vector_independent_signals_message_is_skipped);
    RUN_TEST(test_skip_is_limited_to_the_pseudo_message);
    RUN_TEST(test_float_and_double_signals_are_rejected_not_misread);
    return UNITY_END();
}
