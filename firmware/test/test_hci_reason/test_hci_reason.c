#include "hci_reason.h"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

static void test_common_disconnect_reasons(void) {
    TEST_ASSERT_EQUAL_STRING("supervision timeout (link lost)", hci_reason_str(0x08));
    TEST_ASSERT_EQUAL_STRING("remote user terminated", hci_reason_str(0x13));
    TEST_ASSERT_EQUAL_STRING("local host terminated", hci_reason_str(0x16));
    TEST_ASSERT_EQUAL_STRING("MIC failure (encryption error)", hci_reason_str(0x3D));
}

static void test_unknown_code(void) {
    TEST_ASSERT_EQUAL_STRING("unknown", hci_reason_str(0x99));
    TEST_ASSERT_EQUAL_STRING("unknown", hci_reason_str(0xFF));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_common_disconnect_reasons);
    RUN_TEST(test_unknown_code);
    return UNITY_END();
}
