#include "soft_timer.h"
#include <unity.h>

// Fake clock for soft_timer.
static uint32_t now_ms;
uint32_t millis(void) {
    return now_ms;
}

void setUp(void) {
    now_ms = 0;
}
void tearDown(void) {}

static void test_expires_after_duration(void) {
    soft_timer_t t;
    now_ms = 1000;
    timer_set_relative_ms(&t, 100);
    TEST_ASSERT_TRUE(timer_is_active(&t));

    now_ms = 1099;
    TEST_ASSERT_FALSE(timer_is_expired(&t));
    now_ms = 1100;
    TEST_ASSERT_TRUE(timer_is_expired(&t));
    TEST_ASSERT_FALSE(timer_is_active(&t)); // Cleared once expiry is seen.
}

static void test_survives_millis_wraparound(void) {
    soft_timer_t t;
    now_ms = UINT32_MAX - 49;
    timer_set_relative_ms(&t, 100);

    now_ms = UINT32_MAX;
    TEST_ASSERT_FALSE(timer_is_expired(&t));
    now_ms = 49; // Wrapped: 99 ms elapsed.
    TEST_ASSERT_FALSE(timer_is_expired(&t));
    now_ms = 50;
    TEST_ASSERT_TRUE(timer_is_expired(&t));
}

static void test_seconds_and_minutes(void) {
    soft_timer_t t;
    timer_set_relative_s(&t, 2);
    now_ms = 1999;
    TEST_ASSERT_FALSE(timer_is_expired(&t));
    now_ms = 2000;
    TEST_ASSERT_TRUE(timer_is_expired(&t));

    now_ms = 0;
    timer_set_relative_m(&t, 1);
    now_ms = 59999;
    TEST_ASSERT_FALSE(timer_is_expired(&t));
    now_ms = 60000;
    TEST_ASSERT_TRUE(timer_is_expired(&t));
}

static void test_zeroed_timer_counts_as_expired(void) {
    // Static timers start zeroed; the main loop relies on them firing at once.
    soft_timer_t t = {0};
    now_ms = 12345;
    TEST_ASSERT_TRUE(timer_is_expired(&t));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_expires_after_duration);
    RUN_TEST(test_survives_millis_wraparound);
    RUN_TEST(test_seconds_and_minutes);
    RUN_TEST(test_zeroed_timer_counts_as_expired);
    return UNITY_END();
}
