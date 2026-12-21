#include "levels.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_config_thresholds(void) {
    TEST_ASSERT_EQUAL_UINT8(0, levels_config_from_adc(0));
    TEST_ASSERT_EQUAL_UINT8(0, levels_config_from_adc(305));
    TEST_ASSERT_EQUAL_UINT8(1, levels_config_from_adc(306));
    TEST_ASSERT_EQUAL_UINT8(1, levels_config_from_adc(879));
    TEST_ASSERT_EQUAL_UINT8(2, levels_config_from_adc(880));
    TEST_ASSERT_EQUAL_UINT8(14, levels_config_from_adc(3630));
    TEST_ASSERT_EQUAL_UINT8(15, levels_config_from_adc(3631));
    TEST_ASSERT_EQUAL_UINT8(15, levels_config_from_adc(4095));
}

static void test_config_out_of_range_reading(void) {
    TEST_ASSERT_EQUAL_UINT8(0, levels_config_from_adc(4096));
}

static void test_battery_percent(void) {
    TEST_ASSERT_EQUAL_UINT8(0, levels_battery_percent(2900.0f, 2900.0f, 4200.0f));
    TEST_ASSERT_EQUAL_UINT8(50, levels_battery_percent(3550.0f, 2900.0f, 4200.0f));
    TEST_ASSERT_EQUAL_UINT8(100, levels_battery_percent(4200.0f, 2900.0f, 4200.0f));
}

static void test_battery_percent_clamps(void) {
    TEST_ASSERT_EQUAL_UINT8(0, levels_battery_percent(2500.0f, 2900.0f, 4200.0f));
    TEST_ASSERT_EQUAL_UINT8(100, levels_battery_percent(4400.0f, 2900.0f, 4200.0f));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_config_thresholds);
    RUN_TEST(test_config_out_of_range_reading);
    RUN_TEST(test_battery_percent);
    RUN_TEST(test_battery_percent_clamps);
    return UNITY_END();
}
