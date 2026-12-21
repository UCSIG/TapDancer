#include "parse.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_accepts_values_in_range(void) {
    long v = 0;
    TEST_ASSERT_TRUE(parse_int("0", 0, 15, &v));
    TEST_ASSERT_EQUAL(0, v);
    TEST_ASSERT_TRUE(parse_int("15", 0, 15, &v));
    TEST_ASSERT_EQUAL(15, v);
    TEST_ASSERT_TRUE(parse_int("-40", -128, 127, &v));
    TEST_ASSERT_EQUAL(-40, v);
}

static void test_rejects_out_of_range(void) {
    long v = 7;
    TEST_ASSERT_FALSE(parse_int("16", 0, 15, &v));
    TEST_ASSERT_FALSE(parse_int("-1", 0, 15, &v));
    TEST_ASSERT_EQUAL(7, v); // Untouched on failure.
}

static void test_rejects_malformed_input(void) {
    long v = 7;
    TEST_ASSERT_FALSE(parse_int(NULL, 0, 15, &v));
    TEST_ASSERT_FALSE(parse_int("", 0, 15, &v));
    TEST_ASSERT_FALSE(parse_int("abc", 0, 15, &v)); // atoi() gave 0 here.
    TEST_ASSERT_FALSE(parse_int("3x", 0, 15, &v));
    TEST_ASSERT_FALSE(parse_int("1.5", 0, 15, &v));
    TEST_ASSERT_FALSE(parse_int("-", 0, 15, &v));
    TEST_ASSERT_EQUAL(7, v);
}

static void test_rejects_overflow(void) {
    long v = 7;
    TEST_ASSERT_FALSE(parse_int("99999999999999999999999", 0, 15, &v));
    TEST_ASSERT_EQUAL(7, v);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_accepts_values_in_range);
    RUN_TEST(test_rejects_out_of_range);
    RUN_TEST(test_rejects_malformed_input);
    RUN_TEST(test_rejects_overflow);
    return UNITY_END();
}
