#include "ble_reason.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_common_disconnect_reasons(void) {
    TEST_ASSERT_EQUAL_STRING("supervision timeout (link lost)", ble_hci_reason_str(0x08));
    TEST_ASSERT_EQUAL_STRING("remote user terminated", ble_hci_reason_str(0x13));
    TEST_ASSERT_EQUAL_STRING("local host terminated", ble_hci_reason_str(0x16));
    TEST_ASSERT_EQUAL_STRING("MIC failure (encryption error)", ble_hci_reason_str(0x3D));
}

static void test_pairing_status(void) {
    TEST_ASSERT_EQUAL_STRING("success", ble_pairing_status_str(0x00));
    TEST_ASSERT_EQUAL_STRING("passkey entry failed (canceled or wrong)", ble_pairing_status_str(0x81));
    TEST_ASSERT_EQUAL_STRING("numeric comparison failed (rejected on the device)", ble_pairing_status_str(0x8C));
}

static void test_unknown_code(void) {
    TEST_ASSERT_EQUAL_STRING("unknown", ble_hci_reason_str(0x99));
    TEST_ASSERT_EQUAL_STRING("unknown", ble_hci_reason_str(0xFF));
    TEST_ASSERT_EQUAL_STRING("unknown", ble_pairing_status_str(0x03));
    TEST_ASSERT_EQUAL_STRING("unknown", ble_pairing_status_str(0x8F));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_common_disconnect_reasons);
    RUN_TEST(test_pairing_status);
    RUN_TEST(test_unknown_code);
    return UNITY_END();
}
