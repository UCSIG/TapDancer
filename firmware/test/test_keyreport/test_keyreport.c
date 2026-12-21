#include "keyreport.h"
#include <string.h>
#include <unity.h>

#define KEY_A     0x04
#define KEY_B     0x05
#define KEY_C     0x06
#define MOD_SHIFT 0x02
#define MOD_CTRL  0x01

static hid_keyboard_report_t held;

static hid_keyboard_report_t keys(uint8_t modifier, uint8_t k0, uint8_t k1) {
    hid_keyboard_report_t r;
    memset(&r, 0, sizeof(r));
    r.modifier = modifier;
    r.keycode[0] = k0;
    r.keycode[1] = k1;
    return r;
}

static void assert_keys(uint8_t k0, uint8_t k1, uint8_t k2) {
    const uint8_t expected[6] = {k0, k1, k2, 0, 0, 0};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, held.keycode, 6);
}

void setUp(void) {
    memset(&held, 0, sizeof(held));
}
void tearDown(void) {}

static void test_add_and_remove_single_key(void) {
    hid_keyboard_report_t a = keys(MOD_SHIFT, KEY_A, 0);
    keyreport_add(&held, &a);
    TEST_ASSERT_EQUAL_HEX8(MOD_SHIFT, held.modifier);
    assert_keys(KEY_A, 0, 0);

    keyreport_remove(&held, &a);
    TEST_ASSERT_TRUE(keyreport_is_empty(&held));
}

static void test_two_buttons_held(void) {
    hid_keyboard_report_t a = keys(0, KEY_A, 0);
    hid_keyboard_report_t b = keys(0, KEY_B, 0);
    keyreport_add(&held, &a);
    keyreport_add(&held, &b);
    assert_keys(KEY_A, KEY_B, 0);

    // Releasing the first button keeps the second, packed to the front.
    keyreport_remove(&held, &a);
    assert_keys(KEY_B, 0, 0);
}

static void test_remove_is_order_independent(void) {
    hid_keyboard_report_t ab = keys(0, KEY_A, KEY_B);
    hid_keyboard_report_t c = keys(0, KEY_C, 0);
    keyreport_add(&held, &c);
    keyreport_add(&held, &ab);
    assert_keys(KEY_C, KEY_A, KEY_B);

    hid_keyboard_report_t ba = keys(0, KEY_B, KEY_A);
    keyreport_remove(&held, &ba);
    assert_keys(KEY_C, 0, 0);
}

static void test_same_key_on_two_buttons(void) {
    // Releasing one button must not release the other one's key.
    hid_keyboard_report_t a = keys(0, KEY_A, 0);
    keyreport_add(&held, &a);
    keyreport_add(&held, &a);
    keyreport_remove(&held, &a);
    assert_keys(KEY_A, 0, 0);
    keyreport_remove(&held, &a);
    TEST_ASSERT_TRUE(keyreport_is_empty(&held));
}

static void test_full_report_drops_extra_keys(void) {
    for (uint8_t k = 0; k < 6; k++) {
        hid_keyboard_report_t r = keys(0, (uint8_t)(KEY_A + k), 0);
        keyreport_add(&held, &r);
    }
    hid_keyboard_report_t extra = keys(0, 0x30, 0);
    keyreport_add(&held, &extra);
    for (uint8_t k = 0; k < 6; k++) {
        TEST_ASSERT_EQUAL_HEX8(KEY_A + k, held.keycode[k]);
    }
}

static void test_modifiers_combine(void) {
    hid_keyboard_report_t shift = keys(MOD_SHIFT, 0, 0);
    hid_keyboard_report_t ctrl = keys(MOD_CTRL, KEY_A, 0);
    keyreport_add(&held, &shift);
    keyreport_add(&held, &ctrl);
    TEST_ASSERT_EQUAL_HEX8(MOD_SHIFT | MOD_CTRL, held.modifier);
    keyreport_remove(&held, &ctrl);
    TEST_ASSERT_EQUAL_HEX8(MOD_SHIFT, held.modifier);
}

static void test_consumer_report(void) {
    hid_keyboard_report_t play = keys(0, 0x00, 0xCD);
    TEST_ASSERT_FALSE(keyreport_is_consumer(&play));
    play.keycode[5] = KEYREPORT_CONSUMER_MARKER;
    TEST_ASSERT_TRUE(keyreport_is_consumer(&play));
    TEST_ASSERT_EQUAL_HEX16(0x00CD, keyreport_consumer_usage(&play));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_add_and_remove_single_key);
    RUN_TEST(test_two_buttons_held);
    RUN_TEST(test_remove_is_order_independent);
    RUN_TEST(test_same_key_on_two_buttons);
    RUN_TEST(test_full_report_drops_extra_keys);
    RUN_TEST(test_modifiers_combine);
    RUN_TEST(test_consumer_report);
    return UNITY_END();
}
